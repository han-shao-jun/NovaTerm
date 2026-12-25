/**
 * @file   TerminalPage.cpp
 * @brief  终端页面实现：标签页管理、空工作区欢迎页与终端视图生命周期。
 */
#include "TerminalPage.h"
#include "ui/app/Application.h"
#include "ui/app/UiThemeApplier.h"
#include "mcp/McpService.h"
#include "resources/ResourceSharingService.h"
#include "ui/terminal/TerminalView.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/HistoryRecordingPanel.h"
#include "ui/widgets/TitleBarTabStrip.h"
#include "recording/HistoryService.h"
#include "renderer/TerminalRenderer.h"
#include "service/LanguageManager.h"
#include "service/HistoryRecordingBinding.h"
#include "session/RuntimeConfigCodec.h"
#include "session/SerialHighlightRules.h"
#include "session/TerminalSession.h"
#include "transport/SerialTransport.h"
#include "transport/SshTransport.h"
#include "transport/TelnetTransport.h"

#include "ElaPushButton.h"
#include "ElaText.h"
#include "ElaTheme.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPointer>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <utility>

namespace {

RuntimeConfig localRuntime(TerminalView::LocalShellType type,
                           const QString& wslDistribution,
                           const QString& label,
                           const QString& workingDirectory)
{
    RuntimeConfig runtime = NovaTerm::RuntimeConfigCodec::fromLocalShell(
        static_cast<int>(type), wslDistribution, label, workingDirectory);
    QString interactiveShellKind;
#ifdef Q_OS_WIN
    switch (type) {
    case TerminalView::LocalShellType::Cmd:
        if (QFileInfo(QDir(QCoreApplication::applicationDirPath()).filePath(
                          QStringLiteral("clink-scripts/novaterm_prompt.lua"))).isFile()) {
            interactiveShellKind = QStringLiteral("cmd");
        }
        break;
    case TerminalView::LocalShellType::PowerShell:
        interactiveShellKind = QStringLiteral("powershell");
        break;
    case TerminalView::LocalShellType::Wsl:
        break;
    }
#else
    Q_UNUSED(type);
    interactiveShellKind = QStringLiteral("posix");
#endif
    if (!interactiveShellKind.isEmpty())
        runtime.transport.insert(QStringLiteral("interactiveShellKind"),
                                 interactiveShellKind);
    if (interactiveShellKind == QStringLiteral("cmd"))
        runtime.transport.insert(QStringLiteral("interactiveHookReady"), true);
    return runtime;
}

RuntimeConfig serialRuntime(const SerialConfig& config)
{
    return NovaTerm::RuntimeConfigCodec::fromSerial(config);
}

RuntimeConfig sshRuntime(const SshConfig& config)
{
    return NovaTerm::RuntimeConfigCodec::fromSsh(config);
}

RuntimeConfig telnetRuntime(const TelnetConfig& config)
{
    return NovaTerm::RuntimeConfigCodec::fromTelnet(config);
}

QByteArray sshSecret(const SshConfig& config)
{
    return NovaTerm::RuntimeConfigCodec::sshSecretBytes(config);
}

QString sshBaseTabTitle(const SshConfig& config)
{
    const QString label = config.label.trimmed();
    return label.isEmpty()
        ? QStringLiteral("%1@%2").arg(config.username.trimmed(), config.host.trimmed())
        : label;
}

} // namespace

TerminalPage::TerminalPage(QWidget* parent,
                           std::shared_ptr<NovaTerm::HistoryCompressionService> history)
    : QWidget(parent), _historyRuntime(std::move(history))
{
    _stack = new QStackedWidget(this);
    _stack->setContentsMargins(0, 0, 0, 0);
    _emptyState = buildEmptyState();
    _stack->addWidget(_emptyState);
    _stack->setCurrentWidget(_emptyState);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(_stack);

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });
    connect(_stack, &QStackedWidget::currentChanged, this,
            [this](int) { emitCurrentSessionContext(); });

    retranslateUi();
}

QWidget* TerminalPage::buildEmptyState()
{
    auto* container = new QWidget(_stack);
    auto* outer = new QVBoxLayout(container);
    outer->setContentsMargins(24, 24, 24, 24);
    outer->addStretch(1);

    auto* logo = new QLabel(container);
    logo->setPixmap(QIcon(QStringLiteral(":/icons/app_logo.svg")).pixmap(56, 56));
    logo->setFixedSize(56, 56);
    logo->setAlignment(Qt::AlignCenter);
    outer->addWidget(logo, 0, Qt::AlignHCenter);
    outer->addSpacing(14);

    _emptyTitle = new ElaText(container);
    _emptyTitle->setTextStyle(ElaTextType::BodyStrong);
    _emptyTitle->setTextPixelSize(15);
    _emptyTitle->setAlignment(Qt::AlignHCenter);
    outer->addWidget(_emptyTitle, 0, Qt::AlignHCenter);
    outer->addSpacing(16);

    auto* btnRow = new QHBoxLayout;
    btnRow->setSpacing(10);
    btnRow->addStretch(1);

    _emptyNewButton = new ElaPushButton(container);
    NovaTerm::Ui::stylePrimaryButton(_emptyNewButton, 34);
    connect(_emptyNewButton, &ElaPushButton::clicked,
            this, &TerminalPage::newSessionRequested);
    btnRow->addWidget(_emptyNewButton);

    _emptyLocalButton = new ElaPushButton(container);
    NovaTerm::Ui::styleSecondaryButton(_emptyLocalButton, 34);
    connect(_emptyLocalButton, &ElaPushButton::clicked,
            this, &TerminalPage::newLocalShellRequested);
    btnRow->addWidget(_emptyLocalButton);

    btnRow->addStretch(1);
    outer->addLayout(btnRow);
    outer->addStretch(1);

    const auto refreshTheme = [this]() {
        if (_emptyNewButton)
            NovaTerm::Ui::stylePrimaryButton(_emptyNewButton, 34);
        if (_emptyLocalButton)
            NovaTerm::Ui::styleSecondaryButton(_emptyLocalButton, 34);
    };
    connect(eTheme, &ElaTheme::themeModeChanged, container,
            [refreshTheme](ElaThemeType::ThemeMode) { refreshTheme(); });
    connect(&NovaTerm::Ui::UiThemeApplier::instance(),
            &NovaTerm::Ui::UiThemeApplier::themeChanged,
            container, [refreshTheme](const NovaTerm::Ui::ResolvedUiTheme&) { refreshTheme(); });

    return container;
}

void TerminalPage::setTabStrip(TitleBarTabStrip* tabStrip)
{
    if (_tabStrip == tabStrip)
        return;
    if (_tabStrip)
        QObject::disconnect(_tabStrip, nullptr, this, nullptr);
    _tabStrip = tabStrip;
    if (!_tabStrip)
        return;

    connect(_tabStrip, &TitleBarTabStrip::currentPageChanged, this, [this](QWidget* page) {
        if (auto* tv = qobject_cast<TerminalView*>(page)) {
            if (_stack->indexOf(tv) >= 0)
                _stack->setCurrentWidget(tv);
        } else {
            _stack->setCurrentWidget(_emptyState);
        }
    });
    connect(_tabStrip, &TitleBarTabStrip::tabActivated, this, [this](QWidget* page) {
        if (auto* tv = qobject_cast<TerminalView*>(page)) {
            if (_stack->indexOf(tv) >= 0)
                _stack->setCurrentWidget(tv);
            if (tv->renderer())
                tv->renderer()->setFocus();
        }
    });
    connect(_tabStrip, &TitleBarTabStrip::closeRequested, this, [this](QWidget* page) {
        closeTerminalTab(qobject_cast<TerminalView*>(page));
    });
    connect(_tabStrip, &TitleBarTabStrip::closeOthersRequested, this, [this](QWidget* keep) {
        closeOtherTerminalTabs(qobject_cast<TerminalView*>(keep));
    });
    connect(_tabStrip, &TitleBarTabStrip::editSessionRequested, this, [this](QWidget* page) {
        auto* terminalView = qobject_cast<TerminalView*>(page);
        const auto snapshot = _sessionEditSnapshots.constFind(terminalView);
        if (snapshot != _sessionEditSnapshots.cend()) {
            emit editSessionRequested(terminalView, snapshot->runtime, snapshot->secret);
        }
    });
    connect(_tabStrip, &TitleBarTabStrip::disconnectRequested, this, [this](QWidget* page) {
        auto* terminalView = qobject_cast<TerminalView*>(page);
        if (!terminalView || !terminalView->session())
            return;
        if (!terminalView->session()->disconnectForReconnect())
            updateTerminalTabConnectionAction(terminalView);
    });
    connect(_tabStrip, &TitleBarTabStrip::reconnectRequested, this, [this](QWidget* page) {
        auto* terminalView = qobject_cast<TerminalView*>(page);
        if (!terminalView || !terminalView->session())
            return;
        if (!terminalView->session()->reconnect())
            updateTerminalTabConnectionAction(terminalView);
    });
}

void TerminalPage::retranslateUi()
{
    setWindowTitle(tr("Terminal"));
    if (_emptyTitle)
        _emptyTitle->setText(tr("No active terminal sessions"));
    if (_emptyNewButton) {
        _emptyNewButton->setText(tr("New session"));
        NovaTerm::Ui::fitButtonToText(_emptyNewButton);
    }
    if (_emptyLocalButton) {
        _emptyLocalButton->setText(tr("Local shell"));
        NovaTerm::Ui::fitButtonToText(_emptyLocalButton);
    }
}

TerminalPage::~TerminalPage()
{
    _shuttingDown = true;
    for (TerminalView* terminalView : std::as_const(_terminalViews)) {
        if (!terminalView)
            continue;
        QObject::disconnect(terminalView, nullptr, this, nullptr);
        if (TerminalSession* const session = terminalView->session()) {
            QObject::disconnect(session, &TerminalSession::stateChanged, this, nullptr);
            QObject::disconnect(session, &TerminalSession::connected, this, nullptr);
            QObject::disconnect(session, &TerminalSession::disconnected, this, nullptr);
        }
        if (ITransport* const transport = terminalView->transport())
            QObject::disconnect(transport, nullptr, this, nullptr);
    }
    _terminalViews.clear();
    _sessionEditSnapshots.clear();
}

TerminalView* TerminalPage::currentTerminal() const
{
    if (!_stack)
        return nullptr;
    QWidget* currentWidget = _stack->currentWidget();
    if (auto* terminalView = qobject_cast<TerminalView*>(currentWidget))
        return terminalView;
    return nullptr;
}

void TerminalPage::restoreTerminalFocus()
{
    if (TerminalView* tv = currentTerminal(); tv && tv->renderer())
        tv->renderer()->setFocus();
}

TerminalView* TerminalPage::currentConnectedSshTerminal() const
{
    TerminalView* const terminalView = currentTerminal();
    if (!terminalView
        || !terminalView->property("novatermSshSession").toBool()) {
        return nullptr;
    }

    ITransport* const transport = terminalView->transport();
    return transport && transport->isConnected() ? terminalView : nullptr;
}

QString TerminalPage::uniqueTabTitle(const QString& baseTitle,
                                     const QWidget* excludedPage) const
{
    if (_tabStrip)
        return _tabStrip->uniqueTabTitle(baseTitle, excludedPage);

    const QString trimmed = baseTitle.trimmed();
    if (trimmed.isEmpty())
        return baseTitle;
    auto titleInUse = [this, excludedPage](const QString& candidate) {
        for (const TerminalView* tv : _terminalViews) {
            if (tv == excludedPage)
                continue;
            if (tv && tv->property("novatermSessionLabel").toString() == candidate)
                return true;
        }
        return false;
    };
    if (!titleInUse(trimmed))
        return trimmed;
    for (int suffix = 2;; ++suffix) {
        const QString candidate = QStringLiteral("%1:%2").arg(trimmed).arg(suffix);
        if (!titleInUse(candidate))
            return candidate;
    }
}

void TerminalPage::pastePathToCurrentSshTerminal(const QString& path)
{
    TerminalView* const terminalView = currentConnectedSshTerminal();
    if (terminalView && !path.isEmpty())
        terminalView->pasteText(path);
}

void TerminalPage::synchronizeCurrentSshTerminalPath(const QString& path)
{
    TerminalView* const terminalView = currentConnectedSshTerminal();
    if (!terminalView || path.isEmpty())
        return;
    terminalView->submitText(QStringLiteral("cd %1").arg(path));
}

void TerminalPage::requestCurrentSshTerminalPath()
{
    TerminalView* const terminalView = currentConnectedSshTerminal();
    if (!terminalView) {
        const auto* current = currentTerminal();
        emit sshTerminalPathLookupFailed(
            qobject_cast<SshTransport*>(current ? current->transport() : nullptr));
        return;
    }
    _workingDirectoryRequests.insert(
        terminalView, qobject_cast<SshTransport*>(terminalView->transport()));
    terminalView->requestWorkingDirectory();
}

void TerminalPage::emitCurrentSessionContext()
{
    TerminalView* const terminalView = currentTerminal();
    if (!terminalView) {
        emit currentSessionContextChanged({}, false);
        emit currentSftpContextChanged({}, nullptr);
        emit currentSerialTransferContextChanged(false, {}, nullptr);
        return;
    }

    const QString label = terminalView->property("novatermSessionLabel").toString();
    const bool isSshSession = terminalView->property("novatermSshSession").toBool();
    const ITransport* const transport = terminalView->transport();
    emit currentSessionContextChanged(
        label, isSshSession && transport && transport->isConnected());
    auto* sshTransport = isSshSession
        ? qobject_cast<SshTransport*>(terminalView->transport()) : nullptr;
    emit currentSftpContextChanged(
        label, sshTransport && sshTransport->isConnected() ? sshTransport : nullptr);

    const bool isSerialSession = terminalView->property("novatermSerialSession").toBool();
    TerminalSession* const session = terminalView->session();
    emit currentSerialTransferContextChanged(
        isSerialSession, label,
        isSerialSession && session && session->canTransferFiles()
            ? session->serialFileTransfer() : nullptr);
}

void TerminalPage::openSerialFileTransfer(NovaTerm::FileTransfer::Direction direction)
{
    TerminalView* const terminalView = currentTerminal();
    if (terminalView && terminalView->property("novatermSerialSession").toBool())
        terminalView->openSerialFileTransfer(direction);
}

void TerminalPage::attachTerminalTab(TerminalView* terminalView,
                                     const QString& title,
                                     TransportKind kind)
{
    _stack->addWidget(terminalView);
    if (_tabStrip) {
        _tabStrip->addTab(terminalView, title, kind);
    }
    activateTerminal(terminalView);
}

void TerminalPage::activateTerminal(TerminalView* terminalView)
{
    if (!terminalView) {
        _stack->setCurrentWidget(_emptyState);
        return;
    }
    _stack->setCurrentWidget(terminalView);
    if (_tabStrip)
        _tabStrip->setCurrentPage(terminalView);
    if (terminalView->renderer())
        terminalView->renderer()->setFocus();
}

void TerminalPage::closeTerminalTab(TerminalView* terminalView)
{
    if (!terminalView || _shuttingDown)
        return;
    if (!_terminalViews.contains(terminalView))
        return;

    QObject::disconnect(terminalView, nullptr, this, nullptr);
    if (TerminalSession* const session = terminalView->session()) {
        QObject::disconnect(session, &TerminalSession::stateChanged, this, nullptr);
        QObject::disconnect(session, &TerminalSession::connected, this, nullptr);
        QObject::disconnect(session, &TerminalSession::disconnected, this, nullptr);
    }
    if (ITransport* const transport = terminalView->transport())
        QObject::disconnect(transport, nullptr, this, nullptr);

    _terminalViews.removeAll(terminalView);
    _sessionEditSnapshots.remove(terminalView);
    _workingDirectoryRequests.remove(terminalView);

    if (_tabStrip)
        _tabStrip->removeTab(terminalView);
    _stack->removeWidget(terminalView);
    terminalView->hide();
    terminalView->deleteLater();

    if (QWidget* next = _tabStrip ? _tabStrip->currentPage() : nullptr) {
        if (_stack->indexOf(next) >= 0)
            _stack->setCurrentWidget(next);
    } else if (!_terminalViews.isEmpty()) {
        _stack->setCurrentWidget(_terminalViews.last());
    } else {
        _stack->setCurrentWidget(_emptyState);
    }
    emitCurrentSessionContext();
}

void TerminalPage::closeOtherTerminalTabs(TerminalView* keepView)
{
    if (!keepView || _shuttingDown)
        return;
    const QList<TerminalView*> snapshot = _terminalViews;
    for (TerminalView* tv : snapshot) {
        if (tv && tv != keepView)
            closeTerminalTab(tv);
    }
    activateTerminal(keepView);
}

TerminalView* TerminalPage::addTerminalTab(const QString& title,
                                           TerminalView::LocalShellType type,
                                           const QString& wslDistribution,
                                           const QString& workingDirectory, SessionId historyId)
{
    auto* terminalView = new TerminalView(_stack, _historyRuntime);
    registerTerminalView(terminalView, historyId);
    const QString tabTitle = title.isEmpty()
        ? tr("Terminal %1").arg(_terminalViews.size()) : title;
    attachTerminalTab(terminalView, tabTitle, TransportKind::LocalShell);
    static_cast<void>(replaceTerminalTab(
        terminalView, type, wslDistribution, title, workingDirectory));
    return terminalView;
}

TerminalView* TerminalPage::addSerialTerminalTab(const SerialConfig& config, SessionId historyId)
{
    auto* terminalView = new TerminalView(_stack, _historyRuntime);
    registerTerminalView(terminalView, historyId);
    const QString title = config.label.isEmpty() ? config.portName : config.label;
    attachTerminalTab(terminalView, title, TransportKind::Serial);
    static_cast<void>(replaceTerminalTab(terminalView, config));
    return terminalView;
}

TerminalView* TerminalPage::addTelnetTerminalTab(const TelnetConfig& config, SessionId historyId)
{
    auto* terminalView = new TerminalView(_stack, _historyRuntime);
    registerTerminalView(terminalView, historyId);
    const QString title = config.label.isEmpty()
        ? QStringLiteral("%1:%2").arg(config.host).arg(config.port)
        : config.label;
    attachTerminalTab(terminalView, title, TransportKind::Telnet);
    static_cast<void>(replaceTerminalTab(terminalView, config));
    return terminalView;
}

TerminalView* TerminalPage::addSshTerminalTab(const SshConfig& config, SessionId historyId)
{
    auto* terminalView = new TerminalView(_stack, _historyRuntime);
    registerTerminalView(terminalView, historyId);
    const QString title = uniqueTabTitle(sshBaseTabTitle(config));
    attachTerminalTab(terminalView, title, TransportKind::Ssh);
    static_cast<void>(replaceTerminalTab(terminalView, config));
    return terminalView;
}

SessionId TerminalPage::tabHistoryId(TerminalView* view) const
{
    const auto it = _sessionEditSnapshots.constFind(view);
    return it == _sessionEditSnapshots.cend() ? SessionId{} : it->historyId;
}

void TerminalPage::clearTabHistory(TerminalView* view)
{
    const auto it = _sessionEditSnapshots.find(view);
    if (it != _sessionEditSnapshots.end())
        it->historyId = {};
}

void TerminalPage::setEditSnapshot(TerminalView* view, RuntimeConfig runtime, QByteArray secret)
{
    auto& snapshot = _sessionEditSnapshots[view];
    snapshot.runtime = std::move(runtime);
    snapshot.secret = std::move(secret);
}

void TerminalPage::registerTerminalView(TerminalView* terminalView, SessionId historyId)
{
    _terminalViews.append(terminalView);
    _sessionEditSnapshots[terminalView].historyId = historyId;
    if (!historyId.isNull()) {
        connect(terminalView, &TerminalView::transportAttached, this,
                [this, terminalView](ITransport* transport) {
            const SessionId currentId = tabHistoryId(terminalView);
            if (!currentId.isNull())
                emit historyTransportAttached(transport, currentId);
        });
    }
    if (auto* service = Application::instance().mcpService())
        service->directory().add(terminalView->session());

    connect(terminalView, &QObject::destroyed, this, [this, terminalView]() {
        _terminalViews.removeAll(terminalView);
        _sessionEditSnapshots.remove(terminalView);
        _workingDirectoryRequests.remove(terminalView);
        if (_tabStrip)
            _tabStrip->removeTab(terminalView);
    });
    connect(terminalView, &TerminalView::activityDetected, this, [this, terminalView]() {
        if (!_shuttingDown && _tabStrip)
            _tabStrip->markTabActivity(terminalView);
    });
    connect(terminalView, &TerminalView::workingDirectoryReported,
            this, [this, terminalView](const QString& path) {
        const auto request = _workingDirectoryRequests.find(terminalView);
        if (request == _workingDirectoryRequests.end()) return;
        const auto source = request.value();
        _workingDirectoryRequests.erase(request);
        emit sshTerminalPathResolved(source.data(), path);
    });
    connect(terminalView, &TerminalView::workingDirectoryRequestFailed,
            this, [this, terminalView]() {
        const auto request = _workingDirectoryRequests.find(terminalView);
        if (request == _workingDirectoryRequests.end()) return;
        const auto source = request.value();
        _workingDirectoryRequests.erase(request);
        emit sshTerminalPathLookupFailed(source.data());
    });
    TerminalSession* const session = terminalView->session();
    bindHistoryRecording(session, Application::instance().historyRecording());
    connect(session, &TerminalSession::stateChanged, this,
            [this, terminalView](SessionState) {
        updateTerminalTabConnectionAction(terminalView);
        if (terminalView == currentTerminal()) emitCurrentSessionContext();
    });
    connect(session, &TerminalSession::connected, this,
            [this, terminalView](ITransport*) {
        updateTerminalTabConnectionAction(terminalView);
        if (terminalView == currentTerminal()) emitCurrentSessionContext();
    });
    connect(session, &TerminalSession::disconnected, this,
            [this, terminalView](ITransport*) {
        updateTerminalTabConnectionAction(terminalView);
        if (terminalView == currentTerminal()) emitCurrentSessionContext();
    });
}

namespace {

QString recordingTargetTitle(const TerminalView* view, const TerminalSession* session)
{
    if (!session)
        return {};
    const QString title = session->runtimeConfig().title.trimmed();
    if (!title.isEmpty() || !view)
        return title;
    return view->property("novatermSessionLabel").toString();
}

void refreshHistorySharing(HistoryRecordingPanel* panel)
{
    auto* mcp = Application::instance().mcpService();
    if (!mcp) { panel->setSharingActions({}); return; }
    HistorySharingActions sharing;
    const QPointer<NovaTerm::Mcp::AccessStore> access(&mcp->access());
    sharing.principalId = access->accessId();
    sharing.identityVersion = access->identityVersion(sharing.principalId);
    const auto current = [access, principal = sharing.principalId, identity = sharing.identityVersion] {
        return access && access->enabled() && !principal.isEmpty() && identity
            && access->accessId() == principal && access->identityVersion(principal) == identity;
    };
    sharing.isCurrent = current;
    const QPointer<NovaTerm::Resources::ResourceSharingService> guard(
        Application::instance().resourceSharing().get());
    const auto unavailable = [] {
        return QCoreApplication::translate(
            "HistoryRecordingPanel",
            "MCP access changed or the resource service is unavailable.");
    };
    sharing.importFile = [guard, current, unavailable](
                             QString principal, QString path, std::function<void(QString)> finished) {
        if (!guard || !current()) { finished(unavailable()); return; }
        guard->importFile(principal, path, [finished = std::move(finished)](const auto& result) {
            finished(result.error.isEmpty()
                ? QCoreApplication::translate(
                      "HistoryRecordingPanel",
                      "Imported file %1 (%2 bytes, SHA-256 %3). Available this run; offline analyzers are not yet available.")
                      .arg(result.resourceId).arg(result.byteCount).arg(result.contentHash)
                : result.error);
        });
    };
    sharing.clearImports = [guard, current](QString principal) {
        if (guard && current()) guard->clearImportedFiles(principal);
    };
    panel->setSharingActions(std::move(sharing));
}

} // namespace

void TerminalPage::showHistoryRecording()
{
    auto* recording = Application::instance().historyRecording();
    if (!recording) return;
    auto* panel = findChild<HistoryRecordingPanel*>(QString{}, Qt::FindDirectChildrenOnly);
    if (!panel) {
        panel = new HistoryRecordingPanel(recording, this);
        if (auto* mcp = Application::instance().mcpService())
            connect(&mcp->access(), &NovaTerm::Mcp::AccessStore::changed,
                    panel, [panel] { refreshHistorySharing(panel); });
        panel->setTargetResolver([this] {
            const auto* view = currentTerminal();
            const auto* session = view ? view->session() : nullptr;
            if (!session || session->state() != SessionState::Running)
                return NovaTerm::Recording::RecordingIntent{};
            return NovaTerm::Recording::RecordingIntent{session->id(), session->statistics().generation};
        });
        connect(this, &TerminalPage::currentSessionContextChanged, panel, [this, panel] {
            const auto* view = currentTerminal();
            const auto* session = view ? view->session() : nullptr;
            panel->setRecordingTarget(
                session ? NovaTerm::Recording::RecordingIntent{session->id(), session->statistics().generation}
                        : NovaTerm::Recording::RecordingIntent{},
                session && session->state() == SessionState::Running,
                recordingTargetTitle(view, session));
        });
    }
    const auto* view = currentTerminal();
    const auto* session = view ? view->session() : nullptr;
    panel->setRecordingTarget(
        session ? NovaTerm::Recording::RecordingIntent{session->id(), session->statistics().generation}
                : NovaTerm::Recording::RecordingIntent{},
        session && session->state() == SessionState::Running,
        recordingTargetTitle(view, session));
    refreshHistorySharing(panel);
    panel->show();
    panel->raise();
    panel->activateWindow();
}

void TerminalPage::setTerminalTabTitle(TerminalView* terminalView, const QString& title)
{
    if (_tabStrip)
        _tabStrip->setTabTitle(terminalView, title);
    terminalView->setProperty("novatermSessionLabel", title);
    if (auto* service = Application::instance().mcpService())
        service->directory().setDisplayTitle(terminalView->session(), title);
}

void TerminalPage::updateTerminalTabConnectionAction(TerminalView* terminalView)
{
    if (_shuttingDown || !terminalView || !_tabStrip)
        return;
    TerminalSession* const session = terminalView->session();
    ITransport* const transport = session ? session->transport() : nullptr;
    const bool connected = session && transport
        && session->state() == SessionState::Running
        && transport->isConnected();
    const bool canReconnect = session && session->canReconnect();
    _tabStrip->setTabConnectionState(terminalView, connected, canReconnect);
}

void TerminalPage::restartTerminalWhenClosed(
    TerminalView* terminalView, std::function<void()> restart)
{
    if (!terminalView || !terminalView->session())
        return;

    const QPointer<TerminalView> terminalGuard(terminalView);
    TerminalSession* const session = terminalView->session();
    session->close(CloseMode::Graceful);
    if (session->state() == SessionState::Closed) {
        restart();
        return;
    }

    connect(session, &TerminalSession::stateChanged, this,
            [terminalGuard, restart = std::move(restart)](SessionState state) mutable {
        if (state == SessionState::Closed && terminalGuard)
            restart();
    }, Qt::SingleShotConnection);
}

bool TerminalPage::replaceTerminalTab(TerminalView* terminalView,
                                      TerminalView::LocalShellType type,
                                      const QString& wslDistribution,
                                      const QString& label,
                                      const QString& workingDirectory)
{
    const int index = _terminalViews.indexOf(terminalView);
    if (index < 0)
        return false;

    const QString trimmedLabel = label.trimmed();
    const QString title = trimmedLabel.isEmpty()
        ? tr("Terminal %1").arg(index + 1) : trimmedLabel;
    if (_tabStrip)
        _tabStrip->setTabTransportKind(terminalView, TransportKind::LocalShell);
    setTerminalTabTitle(terminalView, title);
    terminalView->setProperty("novatermSshSession", false);
    terminalView->setProperty("novatermSerialSession", false);
    terminalView->renderer()->setHighlightRules({});
    setEditSnapshot(terminalView, localRuntime(type, wslDistribution, trimmedLabel, workingDirectory));

    const QPointer<TerminalView> terminalGuard(terminalView);
    restartTerminalWhenClosed(terminalView,
        [this, terminalGuard, type, wslDistribution, workingDirectory]() {
        if (!terminalGuard)
            return;
        terminalGuard->startLocalShell(type, wslDistribution, workingDirectory);
        if (ITransport* const transport = terminalGuard->transport()) {
            if (transport->isConnected()) {
                emit localSessionConnected(type);
            } else {
                connect(transport, &ITransport::connected, this,
                        [this, type]() { emit localSessionConnected(type); },
                        Qt::SingleShotConnection);
            }
        }
    });
    emitCurrentSessionContext();
    return true;
}

bool TerminalPage::replaceTerminalTab(TerminalView* terminalView,
                                      const SerialConfig& config)
{
    if (!_terminalViews.contains(terminalView))
        return false;

    const QString title = config.label.trimmed().isEmpty()
        ? config.portName : config.label.trimmed();
    if (_tabStrip)
        _tabStrip->setTabTransportKind(terminalView, TransportKind::Serial);
    setTerminalTabTitle(terminalView, title);
    terminalView->setProperty("novatermSshSession", false);
    terminalView->setProperty("novatermSerialSession", true);
    terminalView->renderer()->setHighlightRules(
        NovaTerm::serialLogHighlightRules());
    setEditSnapshot(terminalView, serialRuntime(config));

    const QPointer<TerminalView> terminalGuard(terminalView);
    restartTerminalWhenClosed(terminalView, [this, terminalGuard, config]() {
        if (!terminalGuard)
            return;
        auto* transport = new SerialTransport(config, terminalGuard);
        const auto runtime = serialRuntime(config);
        if (!terminalGuard->attachTransport(transport, config.lfImpliesCr, &runtime)) {
            delete transport;
            return;
        }
        terminalGuard->session()->setSerialReconnectInterval(config.reconnectSeconds);
        connect(transport, &ITransport::connected, this,
                [this, config]() { emit serialSessionConnected(config); },
                Qt::SingleShotConnection);
        static_cast<void>(terminalGuard->session()->start());
    });
    emitCurrentSessionContext();
    return true;
}

bool TerminalPage::replaceTerminalTab(TerminalView* terminalView,
                                      const TelnetConfig& config)
{
    if (!_terminalViews.contains(terminalView))
        return false;

    const QString title = config.label.trimmed().isEmpty()
        ? QStringLiteral("%1:%2").arg(config.host).arg(config.port)
        : config.label.trimmed();
    if (_tabStrip)
        _tabStrip->setTabTransportKind(terminalView, TransportKind::Telnet);
    setTerminalTabTitle(terminalView, title);
    terminalView->setProperty("novatermSshSession", false);
    terminalView->setProperty("novatermSerialSession", false);
    terminalView->renderer()->setHighlightRules({});
    setEditSnapshot(terminalView, telnetRuntime(config));

    const QPointer<TerminalView> terminalGuard(terminalView);
    restartTerminalWhenClosed(terminalView, [this, terminalGuard, config]() {
        if (!terminalGuard)
            return;
        auto* transport = new TelnetTransport(config, terminalGuard);
        const auto runtime = telnetRuntime(config);
        if (!terminalGuard->attachTransport(transport, false, &runtime)) {
            delete transport;
            return;
        }
        connect(transport, &ITransport::connected, this,
                [this, config]() { emit telnetSessionConnected(config); },
                Qt::SingleShotConnection);
        static_cast<void>(terminalGuard->session()->start());
    });
    emitCurrentSessionContext();
    return true;
}

bool TerminalPage::replaceTerminalTab(TerminalView* terminalView,
                                      const SshConfig& config)
{
    if (!_terminalViews.contains(terminalView))
        return false;

    const QString title = uniqueTabTitle(sshBaseTabTitle(config), terminalView);
    if (_tabStrip)
        _tabStrip->setTabTransportKind(terminalView, TransportKind::Ssh);
    setTerminalTabTitle(terminalView, title);
    terminalView->setProperty("novatermSshSession", true);
    terminalView->setProperty("novatermSerialSession", false);
    terminalView->renderer()->setHighlightRules({});
    setEditSnapshot(terminalView, sshRuntime(config), sshSecret(config));

    const QPointer<TerminalView> terminalGuard(terminalView);
    restartTerminalWhenClosed(terminalView, [this, terminalGuard, config]() {
        if (!terminalGuard)
            return;
        auto* transport = new SshTransport(config, terminalGuard);
        const auto runtime = sshRuntime(config);
        if (!terminalGuard->attachTransport(transport, false, &runtime)) {
            delete transport;
            return;
        }
        connect(transport, &ITransport::connected, this,
                &TerminalPage::emitCurrentSessionContext);
        connect(transport, &ITransport::disconnected, this,
                &TerminalPage::emitCurrentSessionContext);
        connect(transport, &ITransport::connected, this,
                [this, config]() { emit sshSessionConnected(config); },
                Qt::SingleShotConnection);
        static_cast<void>(terminalGuard->session()->start());
    });
    emitCurrentSessionContext();
    return true;
}

void TerminalPage::openLocalTerminal()
{
    TerminalView* terminal = currentTerminal();
    if (terminal) {
        terminal->startLocalShell();
    } else {
        addTerminalTab();
    }
}
