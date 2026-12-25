/**
 * @file TerminalPaneController.h
 * @brief 稳定的终端窗格控制器（M2 NTQ-203），保持 1 Pane : 1 TerminalSession 所有权语义。
 *
 * 替代旧 QWidget TerminalView 的非 UI 职责：
 * - 拥有（或非 owning 借用）一个 TerminalSession；QML delegate 销毁/重建绝不关闭会话。
 * - 负责本地 Shell / 远程 Transport 附着、重连、主动断开、尺寸去抖与串口文件传输输入门禁。
 * - 将 SshTransport::hostKeyRequired 接入 PromptService（NTQ-405A）。
 * - 维持 SessionDirectory 非 owning 注册。
 */
#pragma once

#include "renderer/TerminalColorScheme.h"
#include "session/LocalShellProfile.h"
#include "session/SessionTypes.h"

#include <QFont>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUuid>
#include <memory>

class ITransport;
class SessionDirectory;
class TerminalCore;
class TerminalItem;
class TerminalSession;

namespace NovaTerm {
class HistoryCompressionService;
}

namespace NovaTerm::Ui {

class PromptService;

class TerminalPaneController : public QObject
{
    Q_OBJECT
    // 仅在切换窗格时保存搜索栏状态，不保留结果集。
    Q_PROPERTY(QVariantMap savedSearch MEMBER _savedSearch)
    Q_PROPERTY(QString paneId READ paneId CONSTANT)
    Q_PROPERTY(QString title READ title NOTIFY titleChanged)
    Q_PROPERTY(int sessionState READ sessionStateInt NOTIFY sessionStateChanged)
    Q_PROPERTY(bool canReconnect READ canReconnect NOTIFY sessionStateChanged)
    Q_PROPERTY(bool canTransferFiles READ canTransferFiles NOTIFY sessionStateChanged)
    Q_PROPERTY(bool connected READ isConnected NOTIFY sessionStateChanged)
    Q_PROPERTY(bool connecting READ isConnecting NOTIFY sessionStateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)

public:
    /** @brief 构造并独占一个 TerminalSession（_ownsSession = true）。 */
    explicit TerminalPaneController(
        QObject* parent = nullptr,
        PromptService* promptService = nullptr,
        SessionDirectory* directory = nullptr,
        std::shared_ptr<NovaTerm::HistoryCompressionService> history = {});

    /** @brief 借用既有 TerminalSession（_ownsSession = false，析构不关闭或销毁会话）。 */
    explicit TerminalPaneController(
        TerminalSession* borrowedSession,
        QObject* parent = nullptr,
        PromptService* promptService = nullptr,
        SessionDirectory* directory = nullptr);

    ~TerminalPaneController() override;

    [[nodiscard]] QString paneId() const { return _paneId; }
    [[nodiscard]] QString title() const { return _title.isEmpty() ? QStringLiteral("Terminal") : _title; }
    // 会话名供面板和录制使用，不随终端 OSC 标题变化。
    [[nodiscard]] QString sessionLabel() const
    {
        return _sessionLabel.isEmpty() ? QStringLiteral("Terminal") : _sessionLabel;
    }
    /** @brief 同时设置会话名、标签和标题策略。仅自定义标签阻止 OSC 覆盖。 */
    void setDisplayTitle(const QString& title, bool lockCustomTitle);
    void applyAppearance(const TerminalColorScheme& scheme, const QFont& font);
    /** @brief 应用历史压缩策略（terminal.historyCompression.enabled）。 */
    void applyHistoryPolicy(bool enabled);
    [[nodiscard]] TerminalSession* session() const;
    [[nodiscard]] TerminalCore* core() const;
    [[nodiscard]] ITransport* transport() const;
    [[nodiscard]] TerminalItem* boundView() const;
    [[nodiscard]] bool ownsSession() const noexcept { return _ownsSession; }
    [[nodiscard]] SessionState sessionState() const;
    [[nodiscard]] int sessionStateInt() const { return static_cast<int>(sessionState()); }
    [[nodiscard]] bool canReconnect() const;
    [[nodiscard]] bool canTransferFiles() const;
    [[nodiscard]] bool isConnected() const;
    [[nodiscard]] bool isConnecting() const;
    [[nodiscard]] QString lastError() const { return _lastError; }

    /** @brief 非 owning 绑定/解绑 QML TerminalItem；解绑不影响会话存活。 */
    Q_INVOKABLE void bindView(TerminalItem* item);
    Q_INVOKABLE void unbindView();

    /** @brief 启动本地 Shell（通过 LocalShellTransport，复用统一数据通路）。 */
    Q_INVOKABLE bool startLocalShell();
    bool startLocalShell(const LocalShellConfig& config, RuntimeConfig runtime = {});

    /** @brief 附着远程传输层（SSH / Telnet / Serial）；成功时交由 Session adopt。 */
    bool attachTransport(ITransport* transport,
                         bool lfImpliesCr = false,
                         const RuntimeConfig* runtime = nullptr);
    void detachTransport();

    Q_INVOKABLE bool reconnect();
    Q_INVOKABLE bool disconnectForReconnect();
    Q_INVOKABLE void closeSession();
    Q_INVOKABLE void sendText(const QString& text);
    /** @brief 在已绑定的交互 Shell 查询 $PWD，超时或无效路径返回空串。 */
    bool requestWorkingDirectory();

signals:
    void titleChanged();
    void sessionStateChanged();
    void lastErrorChanged();
    void transportAttached(ITransport* transport);
    void shellFinished();
    void workingDirectoryReported(const QString& path);

private:
    void initCommon();
    void connectSessionSignals();
    void wireHostKeyPrompt(ITransport* transport);
    void syncHighlightRules();
    void flushPendingResize();
    [[nodiscard]] bool isFileTransferInputBlocked() const;

    QString _paneId{QUuid::createUuid().toString(QUuid::WithoutBraces)};
    QString _sessionLabel;
    QString _title;
    bool _customTitleLocked{false};
    QString _lastError;
    QString _cwdMarker;
    QPointer<ITransport> _cwdTransport;
    quint64 _cwdGeneration{0};
    void finishDirectoryRequest(const QString& path);

    QPointer<PromptService> _promptService;
    QPointer<SessionDirectory> _directory;
    std::shared_ptr<NovaTerm::HistoryCompressionService> _historyRuntime;

    QPointer<TerminalSession> _session;
    QPointer<TerminalItem> _boundView;
    QVariantMap _savedSearch;
    int _zoomSteps{0};
    int _savedOffset{0};
    quint64 _savedLine{0};
    qsizetype _savedCell{0};
    quint64 _savedGeneration{0};
    bool _ownsSession{true};
    bool _closed{false};

    QTimer* _resizeDebounce{nullptr};
    int _latestColumns{80};
    int _latestRows{24};
    TerminalColorScheme _scheme{TerminalColorScheme::defaultDark()};
    QFont _font;
    bool _hasCustomFont{false};
    QMetaObject::Connection _viewSizeConn;
    QMetaObject::Connection _hostKeyConn;
};

} // namespace NovaTerm::Ui
