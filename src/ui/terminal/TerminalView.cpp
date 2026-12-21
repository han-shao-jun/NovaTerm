/**
 * @file   TerminalView.cpp
 * @brief  终端视图实现：键盘/输出数据通路、PTY 尺寸去抖与搜索栏。
 *
 * 键盘事件经 TerminalRenderer → TerminalCore → ITransport::write；
 * ITransport::readyRead 经 TerminalCore::writeInput 喂入 libvterm 解析后
 * 触发渲染。resize 事件去抖合并，避免输出风暴。
 */
#include "TerminalView.h"
#include "transport/ITransport.h"
#include "transport/LocalShellTransport.h"
#include "transport/SshTransport.h"
#include "session/TerminalSession.h"
#include "ui/widgets/SshHostKeyDialog.h"
#include "ui/widgets/MessagePrompts.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/SerialFileTransferDialog.h"
#include "session/transfer/SerialFileTransferController.h"
#include "core/terminal/TerminalCore.h"
#include "renderer/TerminalRenderer.h"
#include "renderer/TerminalColorScheme.h"
#include "service/ConfigManager.h"
#include "service/TerminalSchemeStore.h"
#include "service/LanguageManager.h"

#include <QHBoxLayout>
#include <QVBoxLayout>
#include "ElaIconButton.h"
#include "ElaLineEdit.h"
#include "ElaMenu.h"
#include "ElaScrollBar.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDebug>
#include <QDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QTimer>
#include <QContextMenuEvent>
#include <QWheelEvent>

#include <algorithm>
#include <memory>
#include <QFile>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

/** @brief 终端内浮动浮层卡片（圆角 8px + 细边框），用于右上角查找条与底部错误横幅。 */
class TerminalOverlayCard final : public QWidget
{
public:
    explicit TerminalOverlayCard(bool dangerStyle, QWidget* parent)
        : QWidget(parent), _dangerStyle(dangerStyle)
    {
        setAttribute(Qt::WA_StyledBackground, false);
        setAutoFillBackground(false);
        connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode) {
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
        if (_dangerStyle) {
            const QColor base = ElaThemeColor(mode, PopupBase);
            const QColor danger = ElaThemeColor(mode, StatusDanger);
            painter.setPen(QPen(NovaTerm::Ui::withAlpha(danger, 0.65), 1.0));
            painter.setBrush(base);
            painter.drawRoundedRect(r, 8, 8);
            painter.setPen(Qt::NoPen);
            painter.setBrush(NovaTerm::Ui::withAlpha(danger, mode == ElaThemeType::Dark ? 0.16 : 0.10));
            painter.drawRoundedRect(r, 8, 8);
        } else {
            painter.setPen(QPen(ElaThemeColor(mode, PopupBorder), 1.0));
            painter.setBrush(ElaThemeColor(mode, PopupBase));
            painter.drawRoundedRect(r, 8, 8);
        }
    }

private:
    bool _dangerStyle{false};
};

TransportKind transportKindOf(ITransport* transport)
{
    // TerminalView 可能复用同一个 TerminalSession 承载不同后端，因此在
    // attach 时记录真实类型，不能沿用构造时的默认 LocalShell。
    if (qobject_cast<LocalShellTransport*>(transport))
        return TransportKind::LocalShell;
    if (qobject_cast<SshTransport*>(transport))
        return TransportKind::Ssh;
    // 部分轻量渲染测试不会链接 SerialTransport 实现，使用 Qt 元对象的
    // 运行时继承查询可避免为类型识别引入额外链接依赖。
    if (transport && transport->inherits("SerialTransport"))
        return TransportKind::Serial;
    return TransportKind::Custom;
}

} // namespace

// 是否应答 OSC 52 读取查询（terminal.osc52ClipboardRead，默认 false）。
// 应答等于允许远端程序读走本机剪贴板，保守默认关闭。
static bool configuredOsc52ClipboardRead()
{
    return ConfigManager::instance().root()
        .value(QStringLiteral("terminal")).toObject()
        .value(QStringLiteral("osc52ClipboardRead")).toBool(false);
}

static QByteArray terminalTitleSequence(QString title)
{
    // 防止标题内容提前终止 OSC 序列，恢复标题时仅保留普通文本。
    title.remove(QChar(0x1b));
    title.remove(QChar(0x07));
    QByteArray sequence = QByteArrayLiteral("\x1b]2;");
    sequence.append(title.toUtf8());
    sequence.append('\x07');
    return sequence;
}

TerminalView::TerminalView(QWidget* parent, std::shared_ptr<NovaTerm::HistoryCompressionService> history)
    : TerminalView(nullptr, parent, std::move(history))
{
}

TerminalView::TerminalView(TerminalSession* session, QWidget* parent, std::shared_ptr<NovaTerm::HistoryCompressionService> history)
    : QWidget(parent), _historyRuntime(std::move(history))
{
    // ── 初始终端尺寸：用合理的默认值，resizeEvent 会马上更新 ──
    constexpr int kDefaultCols = 80;
    constexpr int kDefaultRows = 24;

    _ownsSession = session == nullptr;
    auto ownedCore = std::unique_ptr<TerminalCore>{};
    if (session) {
        _core = session->core();
    } else {
        ownedCore = std::make_unique<TerminalCore>(kDefaultCols, kDefaultRows);
        _core = ownedCore.get();
    }
    _latestResizeColumns = _core->columns();
    _latestResizeRows = _core->rows();
    // OSC 52 读取查询默认关闭（剪贴板外泄防护），仅配置显式开启时应答。
    _core->setClipboardQueryAnswerEnabled(configuredOsc52ClipboardRead());
    _renderer = new TerminalRenderer(_core, this);
    _session = session ? session : new TerminalSession(_core, this);

    applyColorScheme();
    applyHistoryPolicy();

    buildLayout();
    connectSearchSignals();
    connectSessionSignals();
    connectResizeAndScrollSignals();
    // 首次应用字体也会改变网格，先接收尺寸信号以同步滚动条和 PTY。
    applyFontFromConfig();

    if (_ownsSession) {
        // QObject 按插入顺序销毁子对象。renderer 与 session 均持有 Core 的非拥有
        // 指针，故仅在所有依赖者都已 parent 到 View 之后才 adopt Core —— 这样它们
        // 会先于 Core 销毁，避免拆卸时 UAF。
        _core->setParent(this);
        static_cast<void>(ownedCore.release());
    }

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });
    retranslateUi();
}

void TerminalView::buildLayout()
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // 终端与右侧滚动条并排。滚动条常驻布局，避免首次产生历史时列宽跳动。
    auto* terminalRow = new QHBoxLayout;
    constexpr int gutter = NovaTerm::Ui::Metrics::Gutter;
    terminalRow->setContentsMargins(gutter, 4, 0, 4);
    terminalRow->setSpacing(0);
    terminalRow->addWidget(_renderer);
    _scrollBar = new ElaScrollBar(Qt::Vertical, this);
    _scrollBar->setScrollBarExtent(12);
    _scrollBar->setSingleStep(1);
    _scrollBar->setPageStep(_latestResizeRows);
    _scrollBar->setRange(0, 0);
    terminalRow->addWidget(_scrollBar);
    layout->addLayout(terminalRow, 1);

    _historyStatus = new ElaText(this);
    _historyStatus->setObjectName(QStringLiteral("terminalHistoryStatus"));
    _historyStatus->setTextPixelSize(NovaTerm::Ui::Metrics::Caption);
    _historyStatus->setWordWrap(false);
    _historyStatus->setContentsMargins(gutter, 3, gutter, 3);
    _historyStatus->setAutoFillBackground(true);
    _historyStatus->hide();
    layout->addWidget(_historyStatus);

    // ── 右上角浮动内联查找条（对齐 QML TerminalPane.qml，不挤压终端视口高度）──
    _searchBar = new TerminalOverlayCard(false, this);
    _searchBar->setFixedHeight(40);
    auto* searchLayout = new QHBoxLayout(_searchBar);
    searchLayout->setContentsMargins(8, 4, 6, 4);
    searchLayout->setSpacing(4);
    _searchLine = new ElaLineEdit(_searchBar);
    _searchLine->setObjectName(QStringLiteral("terminalSearchText"));
    _searchLine->setClearButtonEnabled(true);
    _searchLine->setFixedHeight(28);
    searchLayout->addWidget(_searchLine, 1);

    _searchStatus = new ElaText(_searchBar);
    _searchStatus->setObjectName(QStringLiteral("terminalSearchStatus"));
    _searchStatus->setTextStyle(ElaTextType::Caption);
    _searchStatus->setTextPixelSize(11);
    _searchStatus->setWordWrap(false);
    searchLayout->addWidget(_searchStatus);

    // Aa 区分大小写开关
    _searchCaseButton = new ElaPushButton(QStringLiteral("Aa"), _searchBar);
    _searchCaseButton->setCheckable(true);
    _searchCaseButton->setFocusPolicy(Qt::NoFocus);
    _searchCaseButton->setBorderRadius(4);
    _searchCaseButton->setFixedSize(28, 26);
    QFont caseFont = _searchCaseButton->font();
    caseFont.setPixelSize(11);
    caseFont.setBold(true);
    _searchCaseButton->setFont(caseFont);
    searchLayout->addWidget(_searchCaseButton);

    _searchPrevious = new ElaIconButton(ElaIconType::ChevronUp, 11, 26, 26, _searchBar);
    _searchNext = new ElaIconButton(ElaIconType::ChevronDown, 11, 26, 26, _searchBar);
    _searchClose = new ElaIconButton(ElaIconType::Xmark, 11, 26, 26, _searchBar);
    for (auto* button : {_searchPrevious, _searchNext, _searchClose}) {
        button->setFocusPolicy(Qt::NoFocus);
        button->setBorderRadius(4);
        searchLayout->addWidget(button);
    }
    _searchBar->hide();

    // ── 底部浮动连接错误横幅（对齐 QML TerminalPane.qml）──
    _errorBanner = new TerminalOverlayCard(true, this);
    auto* errLayout = new QHBoxLayout(_errorBanner);
    errLayout->setContentsMargins(12, 8, 8, 8);
    errLayout->setSpacing(8);
    auto* errIcon = new ElaIconButton(ElaIconType::CircleExclamation, 14, 18, 18, _errorBanner);
    errIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
    errIcon->setFocusPolicy(Qt::NoFocus);
    NovaTerm::Ui::setStatusIcon(errIcon, NovaTerm::Ui::Status::Error);
    errLayout->addWidget(errIcon, 0, Qt::AlignVCenter);

    _errorBannerText = new ElaText(_errorBanner);
    _errorBannerText->setTextStyle(ElaTextType::Body);
    _errorBannerText->setTextPixelSize(12);
    _errorBannerText->setWordWrap(true);
    errLayout->addWidget(_errorBannerText, 1, Qt::AlignVCenter);

    _errorReconnectButton = new ElaPushButton(_errorBanner);
    NovaTerm::Ui::stylePrimaryButton(_errorReconnectButton, 26);
    _errorReconnectButton->setFocusPolicy(Qt::NoFocus);
    connect(_errorReconnectButton, &ElaPushButton::clicked, this, [this]() {
        hideErrorBanner();
        if (_session)
            static_cast<void>(_session->reconnect());
    });
    errLayout->addWidget(_errorReconnectButton, 0, Qt::AlignVCenter);

    _errorDismissButton = new ElaIconButton(ElaIconType::Xmark, 11, 24, 24, _errorBanner);
    _errorDismissButton->setFocusPolicy(Qt::NoFocus);
    _errorDismissButton->setBorderRadius(4);
    connect(_errorDismissButton, &ElaIconButton::clicked, this, &TerminalView::hideErrorBanner);
    errLayout->addWidget(_errorDismissButton, 0, Qt::AlignVCenter);
    _errorBanner->hide();

    const auto syncChromeSurface = [this](ElaThemeType::ThemeMode mode) {
        const QColor surface = ElaThemeColor(mode, WindowBase);
        if (_historyStatus) {
            QPalette pal = _historyStatus->palette();
            pal.setColor(QPalette::Window, surface);
            _historyStatus->setPalette(pal);
        }
        if (_errorReconnectButton)
            NovaTerm::Ui::stylePrimaryButton(_errorReconnectButton, 26);
        if (_searchCaseButton) {
            if (_searchCaseSensitive)
                NovaTerm::Ui::stylePrimaryButton(_searchCaseButton, 26);
            else
                NovaTerm::Ui::styleSecondaryButton(_searchCaseButton, 26);
            _searchCaseButton->setFixedSize(28, 26);
        }
        if (_searchBar) _searchBar->update();
        if (_errorBanner) _errorBanner->update();
    };
    syncChromeSurface(eTheme->getThemeMode());
    connect(eTheme, &ElaTheme::themeModeChanged, this, syncChromeSurface);

    setFocusProxy(_renderer);
    setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this, &QWidget::customContextMenuRequested,
            this, &TerminalView::setupContextMenu);

    _renderer->installEventFilter(this);
    _searchLine->installEventFilter(this);
}

void TerminalView::updateOverlayGeometry()
{
    if (_searchBar && _searchBar->isVisible()) {
        const int sbW = std::clamp(width() - 36, 240, 380);
        const int sbX = std::max(8, width() - sbW - 22);
        _searchBar->setGeometry(sbX, 8, sbW, 40);
        _searchBar->raise();
    }
    if (_errorBanner && _errorBanner->isVisible()) {
        const int maxW = std::max(240, width() - 44);
        const int h = std::max(40, _errorBanner->sizeHint().height());
        const int y = std::max(8, height() - h - 12 - (_historyStatus && _historyStatus->isVisible() ? _historyStatus->height() : 0));
        _errorBanner->setGeometry(16, y, maxW, h);
        _errorBanner->raise();
    }
}

void TerminalView::showErrorBanner(const QString& message)
{
    if (!_errorBanner || message.trimmed().isEmpty())
        return;
    _errorBannerText->setText(message);
    const bool canRec = _session && _session->canReconnect();
    _errorReconnectButton->setVisible(canRec);
    _errorBanner->show();
    updateOverlayGeometry();
}

void TerminalView::hideErrorBanner()
{
    if (_errorBanner)
        _errorBanner->hide();
}

void TerminalView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateOverlayGeometry();
}

void TerminalView::connectSearchSignals()
{
    _searchDebounce = new QTimer(this);
    _searchDebounce->setSingleShot(true);
    _searchDebounce->setInterval(120);
    connect(_searchDebounce, &QTimer::timeout, this, &TerminalView::submitSearch);
    connect(_searchLine, &QLineEdit::textChanged, this, [this] { startSearch(true); });
    connect(_searchCaseButton, &QPushButton::toggled, this, [this](bool checked) {
        _searchCaseSensitive = checked;
        if (checked)
            NovaTerm::Ui::stylePrimaryButton(_searchCaseButton, 26);
        else
            NovaTerm::Ui::styleSecondaryButton(_searchCaseButton, 26);
        _searchCaseButton->setFixedSize(28, 26);
        startSearch(false);
    });
    connect(_searchPrevious, &QPushButton::clicked, this, [this] { navigateSearch(true); });
    connect(_searchNext, &QPushButton::clicked, this, [this] { navigateSearch(false); });
    connect(_searchClose, &QPushButton::clicked, this, &TerminalView::hideSearch);
    connect(_renderer, &TerminalRenderer::searchJumpFailed, this,
            [this](const QString& error) {
        _searchError = error;
        updateSearchStatus();
    });
    connect(_renderer, &TerminalRenderer::searchMatchUnavailable, this,
            [this](const NovaTerm::SearchMatch& match) {
        if (_currentSearchMatch < 0 || _currentSearchMatch >= qsizetype(_searchMatches.size()))
            return;
        const auto& current = _searchMatches[size_t(_currentSearchMatch)];
        if (current.lineId == match.lineId && current.startCell == match.startCell
            && current.endCell == match.endCell) {
            navigateSearch(false);
        }
    });
    connect(_core, &TerminalCore::searchResultsReady, this,
            [this](const NovaTerm::SearchBatch& batch) {
        if (batch.generation != _searchGeneration || batch.cancelled)
            return;
        _renderer->appendSearchMatches(batch.matches, batch.generation);
        _searchMatches.insert(_searchMatches.end(), batch.matches.begin(), batch.matches.end());
        _searchCompleted = batch.completed;
        if (!batch.error.empty())
            _searchError = QString::fromStdString(batch.error);
        if (_currentSearchMatch < 0 && !_searchMatches.empty())
            navigateSearch(_searchBackwardsOnFirstMatch);
        updateSearchStatus();
    });
}

void TerminalView::connectSessionSignals()
{
    // 这些视图级连接在传输层切换时保持不变，避免反复 attach/detach 重复绑定。
    connect(_core, &TerminalCore::titleChanged, this,
            [this](const QString& title) {
        if (title.startsWith(QStringLiteral("NOVATERM_CWD_"))) {
            // 内部路径探针借用 OSC 2 传递结果；解析后立即恢复用户原有标题。
            // 同批 shell 提示符可能已发布新标题；仅标题未变时才恢复旧标题。
            if (_core->title() == title)
                _core->writeInput(terminalTitleSequence(_lastTerminalTitle));
            if (!_workingDirectoryRequestPending
                || (!_workingDirectoryMarker.isEmpty()
                    && !title.startsWith(_workingDirectoryMarker))) {
                return;
            }
            _workingDirectoryRequestPending = false;
            const QString path = title.mid(_workingDirectoryMarker.size());
            _workingDirectoryMarker.clear();
            if (path.startsWith(QLatin1Char('/')))
                emit workingDirectoryReported(path);
            else
                emit workingDirectoryRequestFailed();
            return;
        }
        _lastTerminalTitle = title;
        emit titleChanged(title);
    });
    connect(_renderer, &TerminalRenderer::activityDetected,
            this, &TerminalView::activityDetected);
    connect(_renderer, &TerminalRenderer::linkOpenFailed, this,
            [this](const QString& link) {
        NovaTerm::Ui::warn(this, tr("Open Link Failed"),
                           tr("Could not open link: %1").arg(link));
    });
    connect(_session, &TerminalSession::connected, this,
            [this](ITransport* transport) {
        if (!_session || _session->transport() != transport)
            return;
        // 重连后恢复对同一 transport 的跟踪，否则第二次断连不再显示重连提示。
        _displayTransport = transport;
        _serialReconnectPromptActive = false;
        hideErrorBanner();
        if (_session->runtimeConfig().transportKind == TransportKind::LocalShell) {
            _localTransport = transport;
            _isLocalShell = true;
        }
    });
    connect(_session, &TerminalSession::disconnected, this,
            [this](ITransport* transport) {
        const bool belongsToView = transport == _displayTransport;
        if (belongsToView)
            _displayTransport = nullptr;
        if (transport == _localTransport) {
            _localTransport = nullptr;
            _isLocalShell = false;
            emit shellFinished();
        }
        if (_core && belongsToView) {
            const QString message = _session && _session->canReconnect()
                ? tr("[Disconnected] Press Enter to reconnect.")
                : tr("[Disconnected].");
            _core->writeInput(
                QStringLiteral("\r\n\x1b[0;33m%1\x1b[0m\r\n")
                    .arg(message).toUtf8());
        }
    });
    connect(_session, &TerminalSession::errorOccurred, this,
            [this](ITransport*, const QString& error) {
        // 串口详细打开错误只在新会话首次连接阶段显示，重连使用等待提示。
        if (_session && _session->runtimeConfig().transportKind == TransportKind::Serial
            && (_session->statistics().connectedAt.isValid()
                || _session->statistics().reconnectCount > 0)) {
            return;
        }
        if (_core && !error.isEmpty()) {
            _core->writeInput(
                QStringLiteral("\r\n\x1b[0;31m%1\x1b[0m\r\n")
                    .arg(tr("[Transport error] %1").arg(error)).toUtf8());
            showErrorBanner(error);
        }
    });
    connect(_session, &TerminalSession::warningOccurred, this,
            [this](ITransport* transport, const QString& warning) {
        if (!_session || _session->transport() != transport
            || !_core || warning.isEmpty()) {
            return;
        }
        // 传输警告每次连接都需可见，不套用详细打开错误的去重规则。
        _core->writeInput(
            QStringLiteral("\r\n\x1b[0;33m%1\x1b[0m\r\n")
                .arg(tr("[Transport warning] %1").arg(warning)).toUtf8());
    });
    connect(_session, &TerminalSession::automaticReconnectAttemptStarted, this, [this] {
        if (!_core)
            return;
        // 每次新连接都会重置 Parser 并清屏，等待提示须重新显示。
        _serialReconnectPromptActive = true;
        _core->writeInput(QStringLiteral("\r\n\x1b[0;33m%1\x1b[0m")
            .arg(tr("[Reconnecting] Waiting for the serial port")).toUtf8());
        _core->writeInput(QByteArrayLiteral("\x1b[0;33m.\x1b[0m"));
    });
    connect(_session, &TerminalSession::stateChanged, this, [this](SessionState state) {
        if (_serialReconnectPromptActive
            && (state == SessionState::Closing || state == SessionState::Closed)) {
            _serialReconnectPromptActive = false;
            if (_core)
                _core->writeInput(QByteArrayLiteral("\r\n"));
        }
    });
    connect(_session, &TerminalSession::automaticReconnectSucceeded, this, [this] {
        if (!_core)
            return;
        _core->writeInput(QStringLiteral("\r\n\x1b[0;32m%1\x1b[0m\r\n")
            .arg(tr("[Reconnected] Automatic reconnection succeeded.")).toUtf8());
    });
}

void TerminalView::connectResizeAndScrollSignals()
{
    const auto historyChanged = [this] {
        if (_historyStatusPending)
            return;
        _historyStatusPending = true;
        QTimer::singleShot(0, this, [this] {
            _historyStatusPending = false;
            updateHistoryStatus();
        });
    };
    connect(_core, &TerminalCore::scrollbackChanged, this, historyChanged);
    connect(_core, &TerminalCore::historyDataReady, this, historyChanged);
    connect(_core, &TerminalCore::historyPolicyChanged, this, historyChanged);
    connect(_renderer, &TerminalRenderer::historyReadMessage, this,
            [this](const QString& message) {
        _historyStatus->setText(message);
        _historyStatus->show();
    });

    // 终端自身选择深浅分类，窗口的 ElaTheme 变化不改变终端颜色。
    connect(&ConfigManager::instance(), &ConfigManager::configChanged, this,
            [this](const QString& path) {
        if (path == QStringLiteral("terminal.historyCompression.enabled")) {
            applyHistoryPolicy();
            return;
        }
        if (path == QStringLiteral("terminal.fontFamily")
            || path == QStringLiteral("terminal.fontSize")) {
            applyFontFromConfig();
            return;
        }
        if (path != QStringLiteral("schemes")
            && path != QStringLiteral("terminal.appearance")
            && path != QStringLiteral("terminal.colorScheme")) {
            return;
        }
        if (_colorSchemeUpdatePending)
            return;
        _colorSchemeUpdatePending = true;
        QTimer::singleShot(0, this, [this] {
            _colorSchemeUpdatePending = false;
            applyColorScheme();
        });
    });

    // PTY 尺寸变更去抖，合并拖动窗口期间的密集 SIGWINCH。
    _resizeDebounce = new QTimer(this);
    _resizeDebounce->setSingleShot(true);
    _resizeDebounce->setInterval(80);
    connect(_resizeDebounce, &QTimer::timeout, this, [this]() {
        if (_session && _session->transport()
            && _latestResizeColumns > 0 && _latestResizeRows > 0) {
            _session->resize(_latestResizeColumns, _latestResizeRows);
        }
    });
    connect(_renderer, &TerminalRenderer::terminalSizeChanged,
            this, [this](int columns, int rows) {
        _latestResizeColumns = columns;
        _latestResizeRows = rows;
        _scrollBar->setPageStep(rows);
        _resizeDebounce->start();
    });

    // 渲染器是滚动状态的唯一来源，这里只做坐标换算；滚动条 0 为最旧历史，
    // maximum 为实时底部。
    connect(_renderer, &TerminalRenderer::scrollStateChanged,
            this, &TerminalView::syncScrollBar);
    connect(_scrollBar, &QAbstractSlider::valueChanged, this, [this](int value) {
        if (_scrollBarSyncing)
            return;
        _renderer->scrollToLine(_scrollBar->maximum() - value);
    });
    syncScrollBar(_renderer->maximumScrollOffset(), _renderer->scrollOffset());
}

TerminalView::~TerminalView()
{
    if (_ownsSession) {
        stopLocalShell();
        detachTransport();
    } else if (_session) {
        QObject::disconnect(_session, nullptr, this, nullptr);
        _session = nullptr;
    }
}

// ═══════════════════════════════════════════════════════════════════
//  本地终端模式
// ═══════════════════════════════════════════════════════════════════

void TerminalView::startLocalShell(LocalShellType type)
{
    // 保留原单参数入口，兼容已有调用；WSL 的明确实例由双参数重载传入。
    startLocalShell(type, {});
}

void TerminalView::startLocalShell(LocalShellType type,
                                   const QString& wslDistribution)
{
    startLocalShell(type, wslDistribution, {});
}

void TerminalView::startLocalShell(LocalShellType type,
                                   const QString& wslDistribution,
                                   const QString& workingDirectory)
{
    LocalShellConfig config;
#ifdef Q_OS_WIN
    // WSL 必须携带下拉框中实际发现的发行版名称，避免多实例环境下
    // 启动 wsl.exe 的默认实例而连接到错误的 Linux 系统。
    switch (type) {
    case LocalShellType::PowerShell:
        config.profile = LocalShellProfiles::windowsPowerShell();
        break;
    case LocalShellType::Wsl:
        config.profile = wslDistribution.trimmed().isEmpty()
            ? LocalShellProfiles::wsl()
            : LocalShellProfiles::wslDistribution(wslDistribution.trimmed());
        break;
    case LocalShellType::Cmd:
        config.profile = LocalShellProfiles::commandPrompt(
            QCoreApplication::applicationDirPath());
        break;
    }
#else
    Q_UNUSED(type);
    Q_UNUSED(wslDistribution);
    config.profile = LocalShellProfiles::platformDefault();
#endif
    config.workingDirectory = workingDirectory.trimmed();
    startLocalShell(config);
}

void TerminalView::startLocalShell(const LocalShellConfig& config)
{
    stopLocalShell();
    detachTransport();

    auto* transport = new LocalShellTransport;
    transport->setSessionConfig(config);
    connect(transport, &ITransport::disconnected, this, [this, transport] {
        if (_localTransport != transport)
            return;
        _localTransport = nullptr;
        _isLocalShell = false;
        emit shellFinished();
    });

    // 强制完成布局后再查询终端尺寸
    if (auto* lay = layout())
        lay->activate();

    // attachTransport 使用 renderer 发布的最新目标尺寸创建 PTY。
    // Core 的 resize 异步执行，此处不能用尚未更新的模型尺寸覆盖目标。

    // ── 临时禁用 scrollback 以消除启动时滚动条异常 ──────────
    // 恢复不限行数策略，不能重新引入旧配置的固定行数上限。
    const int savedHistorySize = TerminalCore::UnlimitedScrollbackLines;
    _core->setScrollbackLimit(0);

    // 每次启动都使用本次 Shell 的配置，避免复用标签时继承旧目标的提示符。
    RuntimeConfig runtime;
    runtime.transportKind = TransportKind::LocalShell;
    runtime.title = config.profile.name;
    runtime.transport = {
        {QStringLiteral("executable"), config.profile.executable},
        {QStringLiteral("arguments"), config.profile.arguments},
        {QStringLiteral("workingDirectory"), config.effectiveWorkingDirectory()},
        {QStringLiteral("interactiveShellKind"), config.profile.interactiveShellKind}};
    if (config.profile.interactiveShellKind == QStringLiteral("cmd")) {
        runtime.transport.insert(QStringLiteral("interactiveHookReady"),
            config.profile.environment.contains(QStringLiteral("CLINK_PATH")));
    }
    // 通过统一的 ITransport 路径桥接
    if (!attachTransport(transport, false, &runtime)) {
        // attach 失败：transport 无 parent、未被 session adopt，
        // 所有权仍在本地 —— 必须在此回收，否则泄漏且 _localTransport
        // 会指向野指针。
        delete transport;
        _core->setScrollbackLimit(savedHistorySize);
        emit shellFinished();
        return;
    }

    _localTransport = transport;
    if (!_session->start()) {
        qWarning() << "TerminalView: LocalShellTransport 启动失败";
        _core->setScrollbackLimit(savedHistorySize);
        _localTransport = nullptr;
        detachTransport();
        emit shellFinished();
        return;
    }

    _isLocalShell = true;

    // shell 启动序列完成后恢复历史缓冲区
    QTimer::singleShot(1500, this, [this, transport]() {
        if (_core && _localTransport == transport)
            _core->setScrollbackLimit(savedHistorySize);
    });
}

void TerminalView::stopLocalShell()
{
    if (!_localTransport)
        return;

    _isLocalShell = false;
    _session->detach();
}

// ═══════════════════════════════════════════════════════════════════
//  远程终端模式 — ITransport 数据桥接
// ═══════════════════════════════════════════════════════════════════

bool TerminalView::attachTransport(ITransport* transport, bool lfImpliesCr,
                                   const RuntimeConfig* runtime)
{
    detachTransport();
    if (!transport)
        return false;
    if (_session->state() == SessionState::Closed
        && !_session->resetForReuse()) {
        qWarning() << "TerminalView: failed to prepare the next session";
        return false;
    }

    // 解析兼容模式在字节进入 InputPump 前排队；其他传输默认关闭。
    // 队列拒绝设置时不可继续启动，否则显示行为会与会话配置不符。
    if (!_core->setLfImpliesCr(lfImpliesCr)) {
        qWarning() << "TerminalView: failed to queue LF compatibility mode";
        return false;
    }

    // libvterm 无需 "teletype" 模式 — 它本身不内置 PTY，
    // 所有 I/O 都通过回调/API 驱动。

    if (runtime) {
        auto config = *runtime;
        config.transportKind = transportKindOf(transport);
        _session->attach(transport, TerminalSession::Ownership::Adopt,
                         std::move(config));
    } else {
        _session->attach(transport, TerminalSession::Ownership::Adopt,
                         transportKindOf(transport));
    }
    _displayTransport = transport;
    emit transportAttached(transport);

    // SSH 在打开 channel 前需要正确的 PTY 尺寸；Serial/Local 对 resize
    // 是幂等或 no-op，统一传入无副作用。
    _session->resize(_latestResizeColumns, _latestResizeRows);

    // SSH 专属：主机密钥首次信任 / 变更必须经用户确认（P6 禁止静默接受）。
    //
    // 传输层是视图的子对象，而确认对话框的 exec() 会开启嵌套模态事件循环：
    // 该循环期间视图可能被任何带外拆卸销毁，随后的连接断开会连带析构
    // TerminalSession 与传输层，exec() 于是退回到一个仍在运行的 lambda，
    // 此时对 ssh 调 acceptHostKey()/rejectHostKey() 等于写已释放内存。
    // 因此这里只捕获 QPointer，弹窗返回后重新判活再触碰传输层。
    if (auto* ssh = qobject_cast<SshTransport*>(transport)) {
        const QPointer<SshTransport> sshGuard(ssh);
        connect(sshGuard, &SshTransport::hostKeyRequired, this,
                [this, sshGuard](const SshHostKeyInfo& info) {
            if (!sshGuard)
                return;
            // 按项目约定挂到窗口一级（Ela 对话框的 parent 不能为空，
            // 且浮层类控件必须落在窗口层），这样对话框比视图活得更久。
            // 此处取 window() 时视图必然健在——它尚未进入任何嵌套循环。
            const auto generation = sshGuard->connectionGeneration();
            const QPointer<TerminalView> viewGuard(this);
            auto* dialog = new SshHostKeyDialog(info, window());
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            sshGuard->setProperty("novatermHostKeyDecisionPending", true);
            const bool accepted = dialog->exec() == QDialog::Accepted;
            if (!sshGuard)
                return;
            sshGuard->setProperty("novatermHostKeyDecisionPending", false);
            // 嵌套事件循环中同一 transport 也可能已经重连，旧决定不能唤醒新握手。
            if (!viewGuard || !sshGuard || viewGuard->_displayTransport != sshGuard.data()
                || sshGuard->connectionGeneration() != generation)
                return;
            if (accepted)
                sshGuard->acceptHostKey();
            else
                sshGuard->rejectHostKey();
        });
    }

    return true;
}

void TerminalView::detachTransport()
{
    if (_session)
        _session->detach();
}

ITransport* TerminalView::transport() const
{
    return _session ? _session->transport() : nullptr;
}

TerminalSession* TerminalView::session() const
{
    return _session.data();
}

void TerminalView::pasteText(const QString& text)
{
    if (!_core || text.isEmpty() || fileTransferActive())
        return;

    _renderer->clearSelection();
    _core->pasteText(text);
    _renderer->setFocus(Qt::ShortcutFocusReason);
}

void TerminalView::pasteFromClipboard()
{
    pasteText(QApplication::clipboard()->text(QClipboard::Clipboard));
}

void TerminalView::submitText(const QString& text)
{
    if (!_core || text.isEmpty() || fileTransferActive())
        return;

    // 粘贴与回车进入同一终端核心命令队列，保证命令完整写入后再执行。
    _renderer->clearSelection();
    _core->pasteText(text);
    QKeyEvent enterEvent(QEvent::KeyPress, Qt::Key_Return,
                         Qt::NoModifier, QStringLiteral("\r"));
    _core->processKeyPress(&enterEvent);
    _renderer->setFocus(Qt::ShortcutFocusReason);
}

void TerminalView::requestWorkingDirectory()
{
    if (!_core || _workingDirectoryRequestPending || fileTransferActive())
        return;

    _workingDirectoryRequestPending = true;
    const quint64 generation = ++_workingDirectoryRequestGeneration;
    _workingDirectoryMarker = QStringLiteral("NOVATERM_CWD_%1:")
        .arg(generation);

    // printf 通过终端现有 OSC 2 解析通道返回 $PWD，不解析易受提示符影响的屏幕文本。
    submitText(QStringLiteral("printf '\\033]2;%1%s\\007' \"$PWD\"")
                   .arg(_workingDirectoryMarker));
    QTimer::singleShot(WorkingDirectoryRequestTimeoutMs, this,
                       [this, generation]() {
        if (!_workingDirectoryRequestPending
            || generation != _workingDirectoryRequestGeneration) {
            return;
        }
        _workingDirectoryRequestPending = false;
        _workingDirectoryMarker.clear();
        emit workingDirectoryRequestFailed();
    });
}

// ═══════════════════════════════════════════════════════════════════
//  主题适配
// ═══════════════════════════════════════════════════════════════════

void TerminalView::applyHistoryPolicy()
{
    NovaTerm::HistoryCompressionPolicy policy;
    policy.enabled = ConfigManager::get<bool>(QStringLiteral("terminal.historyCompression.enabled"));
    static_cast<void>(_core->configureHistory(_historyRuntime, policy));
}
void TerminalView::updateHistoryStatus()
{
    const bool enabled = ConfigManager::get<bool>(QStringLiteral("terminal.historyCompression.enabled"));
    if (!_historyMemoryCheck.isValid() || _historyMemoryCheck.elapsed() >= 1000) {
        _historyMemoryCheck.start();
#ifdef Q_OS_WIN
        MEMORYSTATUSEX memory{}; memory.dwLength = sizeof(memory);
        if (GlobalMemoryStatusEx(&memory)) _historyMemoryPressure = memory.ullAvailPhys < 512ULL * 1024 * 1024;
#elif defined(Q_OS_LINUX)
        QFile info(QStringLiteral("/proc/meminfo"));
        if (info.open(QIODevice::ReadOnly)) for (const auto& line : info.readAll().split('\n')) {
            if (line.startsWith("MemAvailable:")) {
                const auto fields = line.simplified().split(' ');
                _historyMemoryPressure = fields.size() > 1 && fields[1].toULongLong() < 512ULL * 1024;
                break;
            }
        }
#endif
    }
    const auto stats = _core->scrollbackStatistics();
    _historyStatus->setVisible(enabled || stats.compressedBytes > 0 || stats.storageErrors > 0 || _historyMemoryPressure);
    const auto resident = stats.effectiveBytes + stats.retainedBySnapshots + stats.decodedBytes + stats.temporaryBytes;
    QString text = tr("History: %1 MiB resident, %2 MiB saved; %3 lines evicted")
        .arg(double(resident) / (1024 * 1024), 0, 'f', 1)
        .arg(double(stats.savedBytes) / (1024 * 1024), 0, 'f', 1).arg(stats.evictedLines);
    if (enabled && !_core->historyCompressionAvailable()) text += tr(" — Compression unavailable: shared workspace is full");
    if (_historyMemoryPressure) text += tr(" — Low system memory: old history may be evicted");
    if (stats.compressionFailures || stats.storageErrors) text += tr(" — History storage errors: %1").arg(stats.compressionFailures + stats.storageErrors);
    if (_historyRuntime) {
        const auto process = _historyRuntime->statistics();
        _historyStatus->setToolTip(tr("All terminals: %4 MiB history charge. Shared decode cache: %1 MiB; workspace reservations: %2 MiB; queued tasks: %3. History uses a separate budget per terminal.")
            .arg(double(process.resources.decodedBytes) / (1024 * 1024), 0, 'f', 1)
            .arg(double(process.resources.reservedTemporaryBytes) / (1024 * 1024), 0, 'f', 1).arg(process.outstandingTasks).arg(double(process.residentHistoryCharge) / (1024 * 1024), 0, 'f', 1));
    }
    _historyStatus->setText(text);
}

void TerminalView::applyColorScheme()
{
    if (!_renderer)
        return;

    const bool isDark = ConfigManager::get<QString>(
        QStringLiteral("terminal.appearance"), QStringLiteral("dark")) != QStringLiteral("light");
    QString error;
    const TerminalColorScheme scheme = TerminalSchemeStore::resolve(
        ConfigManager::instance().root(), isDark, &error);
    if (!error.isEmpty())
        qWarning().noquote() << error;

    _renderer->setColorScheme(scheme);

    // 同步容器背景色
    QColor bg = scheme.background;
    setAutoFillBackground(true);
    QPalette p = QApplication::palette();
    p.setColor(backgroundRole(), bg);
    setPalette(p);
}

void TerminalView::applyFontFromConfig()
{
    if (!_renderer)
        return;
    const QString family = ConfigManager::get<QString>(
        QStringLiteral("terminal.fontFamily"), QStringLiteral("Cascadia Code")).trimmed();
    const int pointSize = std::clamp(
        ConfigManager::get<int>(QStringLiteral("terminal.fontSize"), 12), 6, 96);
    QFont font = _renderer->font();
    if (!family.isEmpty())
        font.setFamily(family);
    font.setPointSize(pointSize);
    _renderer->setFont(font);
}

// ═══════════════════════════════════════════════════════════════════
//  右键菜单
// ═══════════════════════════════════════════════════════════════════

bool TerminalView::fileTransferActive()
{
    // Session 门面按需创建控制器；检查到串口后记录观察指针，输入不经 UI
    // 保存或转发。断线和重绑期间旧控制器仍需保持门禁直至 Session 中止它。
    if (!_serialFileTransfer && _session && _session->canTransferFiles())
        _serialFileTransfer = _session->serialFileTransfer();
    return _serialFileTransfer && _serialFileTransfer->isActive();
}

void TerminalView::openSerialFileTransfer(NovaTerm::FileTransfer::Direction direction)
{
    showFileTransfer();
    // setDirection 在活动传输期间不生效，保持窗口已锁定的设置。
    if (_transferDialog)
        _transferDialog->setDirection(direction);
}

void TerminalView::showFileTransfer()
{
    if (!_session || !_session->canTransferFiles())
        return;
    auto* controller = _session->serialFileTransfer();
    if (!controller)
        return;
    if (_transferDialog && _transferDialog->controller() != controller) {
        // 重绑后旧窗口观察的控制器可能已经析构，不能复用它启动新通道。
        _transferDialog->deleteLater();
        _transferDialog.clear();
    }
    _serialFileTransfer = controller;
    if (!_transferDialog) {
        QWidget* owner = window();
        _transferDialog = new SerialFileTransferDialog(controller,
            NovaTerm::FileTransfer::Direction::Send, owner ? owner : this);
    }
    _transferDialog->show();
    _transferDialog->raise();
    _transferDialog->activateWindow();
}

void TerminalView::setupContextMenu(const QPoint& pos)
{
    auto* menu = new ElaMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setMenuItemHeight(27);

    // 菜单弹出后终端仍可能滚动，操作始终指向右击时的地址。
    const QPoint local = _renderer->mapFrom(this, pos);
    if (_renderer->rect().contains(local)) {
        const QString link = _renderer->linkAtPosition(local);
        if (!link.isEmpty()) {
            connect(menu->addElaIconAction(ElaIconType::Link, tr("Open Link")),
                    &QAction::triggered, _renderer, [renderer = _renderer, link] {
                renderer->openNetworkLink(link);
            });
            connect(menu->addElaIconAction(ElaIconType::Copy, tr("Copy Link Address")),
                    &QAction::triggered, this, [link] {
                QApplication::clipboard()->setText(link);
            });
            menu->addSeparator();
        }
    }

    connect(menu->addElaIconAction(ElaIconType::Copy, tr("Copy\tCtrl+Shift+C")),
            &QAction::triggered, _renderer, &TerminalRenderer::copySelection);

    auto* paste = menu->addElaIconAction(ElaIconType::Paste, tr("Paste\tCtrl+Shift+V"));
    paste->setEnabled(!fileTransferActive());
    connect(paste, &QAction::triggered, this, &TerminalView::pasteFromClipboard);

    if (_session && _session->canTransferFiles()) {
        menu->addSeparator();
        connect(menu->addElaIconAction(ElaIconType::FileArrowUp, tr("Serial File Transfer")),
                &QAction::triggered, this, &TerminalView::showFileTransfer);
    }

    menu->addSeparator();

    connect(menu->addElaIconAction(ElaIconType::MagnifyingGlass, tr("Find\tCtrl+F")),
            &QAction::triggered, this, &TerminalView::showSearch);

    menu->addSeparator();

    connect(menu->addElaIconAction(ElaIconType::MagnifyingGlassPlus, tr("Zoom In\tCtrl++")),
            &QAction::triggered, _renderer, &TerminalRenderer::zoomIn);

    connect(menu->addElaIconAction(ElaIconType::MagnifyingGlassMinus, tr("Zoom Out\tCtrl+-")),
            &QAction::triggered, _renderer, &TerminalRenderer::zoomOut);

    connect(menu->addElaIconAction(ElaIconType::ArrowRotateRight, tr("Reset Zoom\tCtrl+0")),
            &QAction::triggered, this, &TerminalView::applyFontFromConfig);

    menu->addSeparator();

    // 回看位置快速跳转；已在对应端时置灰。
    QAction* scrollTopAction =
        menu->addElaIconAction(ElaIconType::ArrowUpToLine, tr("Scroll to Top"));
    scrollTopAction->setEnabled(
        _renderer->scrollOffset() < _renderer->maximumScrollOffset());
    connect(scrollTopAction, &QAction::triggered,
            _renderer, &TerminalRenderer::scrollToTop);

    QAction* scrollBottomAction =
        menu->addElaIconAction(ElaIconType::ArrowDownToLine, tr("Scroll to Bottom"));
    scrollBottomAction->setEnabled(_renderer->scrollOffset() > 0);
    connect(scrollBottomAction, &QAction::triggered,
            _renderer, &TerminalRenderer::scrollToBottom);

    menu->addSeparator();

    connect(menu->addElaIconAction(ElaIconType::Broom, tr("Clear Scrollback")),
            &QAction::triggered, _core, &TerminalCore::clearScrollback);

    connect(menu->addElaIconAction(ElaIconType::BroomWide, tr("Clear All")),
            &QAction::triggered, this, [this] {
        if (!_core->clearAll()) {
            NovaTerm::Ui::warn(this, tr("Clear All Failed"),
                tr("The terminal is busy. Please try clearing it again shortly."));
            return;
        }
        _renderer->clearSelection();
        hideSearch();
        _renderer->setFocus(Qt::MouseFocusReason);
    });
    connect(menu->addElaIconAction(ElaIconType::SquareCheck, tr("Select All")),
            &QAction::triggered, _renderer, &TerminalRenderer::selectAll);

    menu->popup(mapToGlobal(pos));
}

// ═══════════════════════════════════════════════════════════════════
//  eventFilter — 终端粘贴、搜索快捷键与尺寸事件
// ═══════════════════════════════════════════════════════════════════

bool TerminalView::eventFilter(QObject* obj, QEvent* event)
{
    // 必须在文件传输输入门禁之前处理；这些键仅控制本地视图。
    if ((obj == _renderer || obj == _searchLine) && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        auto modifiers = key->modifiers();
        modifiers.setFlag(Qt::KeypadModifier, false);
        const bool navigationModifiers = modifiers == Qt::NoModifier
            || modifiers == Qt::ShiftModifier;
        if (navigationModifiers && !_searchBar->isHidden()
            && (key->key() == Qt::Key_F3
                || (obj == _searchLine && (key->key() == Qt::Key_Return
                                          || key->key() == Qt::Key_Enter)))) {
            navigateSearch(modifiers == Qt::ShiftModifier);
            return true;
        }
    }
    if (obj == _renderer && fileTransferActive()) {
        if (event->type() == QEvent::ContextMenu) {
            auto* context = static_cast<QContextMenuEvent*>(event);
            setupContextMenu(mapFromGlobal(context->globalPos()));
            event->accept();
            return true;
        }
        if (event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            auto mods = key->modifiers();
            mods.setFlag(Qt::KeypadModifier, false);
            if (key->matches(QKeySequence::Find)) {
                showSearch();
            } else if (key->key() == Qt::Key_Menu
                       || (key->key() == Qt::Key_F10
                           && mods == Qt::ShiftModifier)) {
                setupContextMenu(_renderer->mapTo(this, _renderer->rect().center()));
            } else if (key->matches(QKeySequence::Copy)
                || (key->key() == Qt::Key_C
                    && mods == (Qt::ControlModifier | Qt::ShiftModifier))) {
                _renderer->copySelection();
            } else if (mods == Qt::ShiftModifier) {
                if (key->key() == Qt::Key_PageUp || key->key() == Qt::Key_PageDown) {
                    _renderer->scrollLines(key->key() == Qt::Key_PageUp
                        ? _core->rows() : -_core->rows());
                } else if (key->key() == Qt::Key_Home) {
                    _renderer->scrollToTop();
                } else if (key->key() == Qt::Key_End) {
                    _renderer->scrollToBottom();
                }
            }
            event->accept();
            return true;
        }
        if (event->type() == QEvent::Wheel) {
            auto* wheel = static_cast<QWheelEvent*>(event);
            const int delta = wheel->angleDelta().y() != 0
                ? wheel->angleDelta().y() : wheel->pixelDelta().y() * 3;
            _transferWheelAccum += delta;
            const int notches = _transferWheelAccum / 120;
            _transferWheelAccum -= notches * 120;
            if (wheel->modifiers().testFlag(Qt::ControlModifier)) {
                for (int n = 0; n < std::abs(notches); ++n) {
                    if (notches > 0)
                        _renderer->zoomIn();
                    else
                        _renderer->zoomOut();
                }
            } else {
                _renderer->scrollLines(notches * 3);
            }
            event->accept();
            return true;
        }
        // IME、鼠标及焦点报告也会产生协议字节。准备阶段就消费它们，避免
        // 新命令持续进入 Parser 而阻塞旧输出屏障。本地复制和右键菜单仍可用。
        if (event->type() == QEvent::InputMethod
            || event->type() == QEvent::ShortcutOverride
            || event->type() == QEvent::MouseButtonPress
            || event->type() == QEvent::MouseButtonRelease
            || event->type() == QEvent::MouseButtonDblClick
            || event->type() == QEvent::MouseMove
            || event->type() == QEvent::FocusIn
            || event->type() == QEvent::FocusOut) {
            event->accept();
            return true;
        }
    } else if (obj == _renderer) {
        _transferWheelAccum = 0;
    }
    if (obj == _renderer
        && (event->type() == QEvent::MouseButtonPress
            || event->type() == QEvent::MouseButtonDblClick
            || event->type() == QEvent::MouseButtonRelease)) {
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (mouse->button() == Qt::MiddleButton) {
            // 双击事件代表第二次按下；释放只消费，避免重复粘贴或向远端
            // 上报未配对的鼠标释放事件。
            if (event->type() != QEvent::MouseButtonRelease) {
                pasteFromClipboard();
                _renderer->setFocus(Qt::MouseFocusReason);
                emit activityDetected();
            }
            event->accept();
            return true;
        }
    }
    if (obj == _searchLine && event->type() == QEvent::KeyPress
        && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        hideSearch();
        return true;
    }
    if (obj == _renderer && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        auto mods = key->modifiers();
        mods.setFlag(Qt::KeypadModifier, false);
        if (key->matches(QKeySequence::Find)) {
            showSearch();
            return true;
        }
        if (mods == Qt::ShiftModifier) {
            if (key->key() == Qt::Key_PageUp || key->key() == Qt::Key_PageDown) {
                _renderer->scrollLines(key->key() == Qt::Key_PageUp
                    ? _core->rows() : -_core->rows());
                return true;
            }
            if (key->key() == Qt::Key_Home) {
                _renderer->scrollToTop();
                return true;
            }
            if (key->key() == Qt::Key_End) {
                _renderer->scrollToBottom();
                return true;
            }
        }
        if (mods == (Qt::ControlModifier | Qt::ShiftModifier)) {
            if (key->key() == Qt::Key_C) {
                _renderer->copySelection();
                return true;
            }
            if (key->key() == Qt::Key_V) {
                pasteFromClipboard();
                emit activityDetected();
                return true;
            }
        }
        // 部分键盘布局需要 Shift 才能输入加号，严格排除 Alt/Meta 组合。
        if ((mods & Qt::ControlModifier) && !(mods & Qt::AltModifier) && !(mods & Qt::MetaModifier)
            && (!(mods & Qt::ShiftModifier) || key->key() == Qt::Key_Plus)) {
            if (key->key() == Qt::Key_Plus || key->key() == Qt::Key_Equal) {
                _renderer->zoomIn();
                return true;
            }
            if (key->key() == Qt::Key_Minus) {
                _renderer->zoomOut();
                return true;
            }
            if (key->key() == Qt::Key_0 && !(mods & Qt::ShiftModifier)) {
                applyFontFromConfig();
                return true;
            }
        }
    }
    if (obj == _renderer && event->type() == QEvent::Resize) {
        // 去抖：重启定时器，只在尺寸稳定（80ms 内无新 resize 事件）后
        // 把当前终端尺寸同步给 PTY。拖动期间不会反复发送 SIGWINCH。
        // TerminalRenderer 已保证 _core 的尺寸不会跌到病态极小值，
        // 这里读取的 _core->columns()/rows() 始终是有效尺寸。
        // terminalSizeChanged 携带计算出的目标尺寸。该事件可能在 TerminalCore
        // 应用其异步 resize 之前就已到达。
    }
    return QWidget::eventFilter(obj, event);
}

void TerminalView::retranslateUi()
{
    if (_historyStatus) updateHistoryStatus();
    if (_searchLine)
        _searchLine->setPlaceholderText(tr("Find in scrollback"));
    if (_searchCaseButton) {
        _searchCaseButton->setToolTip(tr("Match case"));
        _searchCaseButton->setAccessibleName(tr("Match case"));
    }
    _searchPrevious->setToolTip(tr("Previous match (Shift+Enter / Shift+F3)"));
    _searchPrevious->setAccessibleName(tr("Previous"));
    _searchNext->setToolTip(tr("Next match (Enter / F3)"));
    _searchNext->setAccessibleName(tr("Next"));
    _searchClose->setToolTip(tr("Close search (Esc)"));
    _searchClose->setAccessibleName(tr("Close"));
    _searchLine->setAccessibleName(tr("Find in scrollback"));
    if (_errorReconnectButton) {
        _errorReconnectButton->setText(tr("Reconnect"));
        NovaTerm::Ui::fitButtonToText(_errorReconnectButton);
    }
    if (_errorDismissButton) {
        _errorDismissButton->setToolTip(tr("Dismiss"));
        _errorDismissButton->setAccessibleName(tr("Dismiss"));
    }
    updateSearchStatus();
}

void TerminalView::showSearch()
{
    const bool reopening = _searchBar->isHidden();
    _searchBar->show();
    updateOverlayGeometry();
    _searchLine->setFocus(Qt::ShortcutFocusReason);
    _searchLine->selectAll();
    if (reopening)
        startSearch();
}

void TerminalView::hideSearch()
{
    _searchDebounce->stop();
    ++_searchGeneration;
    _core->cancelSearch(_searchGeneration);
    _renderer->clearSearchMatches();
    _searchMatches.clear();
    _currentSearchMatch = -1;
    _searchCompleted = true;
    _searchError.clear();
    updateSearchStatus();
    _searchBar->hide();
    _renderer->setFocus(Qt::ShortcutFocusReason);
}

void TerminalView::startSearch(bool delayed)
{
    _searchDebounce->stop();
    ++_searchGeneration;
    // 输入变化时立即取消上一代；等待去抖期间也不能继续扫描或接纳旧结果。
    _core->cancelSearch(_searchGeneration - 1);
    _renderer->clearSearchMatches();
    _searchMatches.clear();
    _currentSearchMatch = -1;
    _searchBackwardsOnFirstMatch = false;
    _searchError.clear();
    const QString text = _searchLine->text();
    _searchCompleted = text.isEmpty() || _searchBar->isHidden();
    updateSearchStatus();
    if (_searchCompleted)
        return;
    if (delayed)
        _searchDebounce->start();
    else
        submitSearch();
}

void TerminalView::submitSearch()
{
    _searchDebounce->stop();
    NovaTerm::SearchRequest request;
    request.query = _searchLine->text().toStdString();
    request.caseSensitive = _searchCaseSensitive;
    request.generation = _searchGeneration;
    request.resultBatchSize = 128;
    request.maximumResults = 100'000;
    _core->searchScrollback(std::move(request));
}

void TerminalView::navigateSearch(bool backwards)
{
    if (_searchDebounce->isActive()) {
        // Enter/F3 显式查找时立即提交；首批到达后应用本次导航方向。
        _searchBackwardsOnFirstMatch = backwards;
        submitSearch();
        return;
    }
    const qsizetype count = qsizetype(_searchMatches.size());
    if (count == 0)
        return;
    const auto history = _core->scrollbackSnapshot();
    qsizetype index = _currentSearchMatch;
    for (qsizetype tried = 0; tried < count; ++tried) {
        index = index < 0 ? (backwards ? count - 1 : 0)
            : (index + (backwards ? count - 1 : 1)) % count;
        if (_renderer->scrollToSearchMatch(_searchMatches[size_t(index)], history)) {
            _currentSearchMatch = index;
            _searchError.clear();
            updateSearchStatus();
            return;
        }
    }
    // 快照中的命中已全部淘汰，重新查询当前历史而非跳转到错误位置。
    startSearch();
}

void TerminalView::updateSearchStatus()
{
    const bool hasMatches = !_searchMatches.empty();
    _searchPrevious->setEnabled(hasMatches);
    _searchNext->setEnabled(hasMatches);
    _searchStatus->setToolTip(_searchError);
    if (!_searchError.isEmpty())
        _searchStatus->setText(tr("Search failed"));
    else if (hasMatches)
        _searchStatus->setText(tr("%1 / %2%3").arg(_currentSearchMatch + 1)
            .arg(qulonglong(_searchMatches.size())).arg(_searchCompleted ? QString() : QStringLiteral("…")));
    else if (!_searchCompleted)
        _searchStatus->setText(tr("Searching…"));
    else
        _searchStatus->setText(_searchLine->text().isEmpty() ? QString() : tr("No matches"));
}

void TerminalView::syncScrollBar(int maximumOffset, int offset)
{
    // 量程与取值必须在同一次同步里完成：历史追加会同时抬高 maximum 与
    // offset，若只 setRange 而不显式 setValue，停在实时底部的滑块会被留在
    // 旧的 maximum 上，看起来像自己往回滑进了历史。
    // 不用 QSignalBlocker 而用标志位：rangeChanged 仍需送达 ElaScrollBar
    // 自身的 onRangeChanged（维护其 _pTargetMaximum），只需让本类的
    // valueChanged 处理器认出这是同步写入、不要反向驱动渲染器。
    _scrollBarSyncing = true;
    _scrollBar->setRange(0, std::max(0, maximumOffset));
    _scrollBar->setValue(_scrollBar->maximum()
                         - std::clamp(offset, 0, _scrollBar->maximum()));
    _scrollBarSyncing = false;
}
