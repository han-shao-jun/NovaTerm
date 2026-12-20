/**
 * @file PromptService.h
 * @brief 通用异步确认服务与 SSH 主机密钥确认门禁（M2 NTQ-405A / M4 NTQ-405）。
 *
 * 契约与安全不变量：
 * - 所有请求由 C++ 分配唯一 requestId，绑定目标 paneId、Session、transport 弱引用与
 *   connectionGeneration。
 * - QML 仅展示摘要并回传 (requestId, accepted)；权限与握手决策完全留在 C++。
 * - 等待主机密钥确认期间保持 transport 上 novatermHostKeyDecisionPending=true，
 *   禁止建立 MCP 文件传输绑定；仅所属活动 requestId 结算或取消时清除该属性。
 * - 拒绝、关闭、超时、无可用 UI、断开或换绑时 fail-closed：对仍在等待的原握手
 *   显式调用 rejectHostKey()，防止 SSH 工作线程永久阻塞。
 * - 重复、未知或过期（generation / transport 不匹配）响应一律忽略，不得影响新握手。
 */
#pragma once

#include "session/SessionTypes.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <functional>

class ITransport;
class SshTransport;
class TerminalSession;

namespace NovaTerm::Ui {

class PromptService final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool hasActivePrompt READ hasActivePrompt NOTIFY activePromptChanged)
    Q_PROPERTY(quint64 activeRequestId READ activeRequestId NOTIFY activePromptChanged)
    Q_PROPERTY(bool activeIsHostKey READ activeIsHostKey NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeTitle READ activeTitle NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeMessage READ activeMessage NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeAcceptLabel READ activeAcceptLabel NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeRejectLabel READ activeRejectLabel NOTIFY activePromptChanged)
    Q_PROPERTY(bool activeDanger READ activeDanger NOTIFY activePromptChanged)
    Q_PROPERTY(bool activeIsNotice READ activeIsNotice NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeHost READ activeHost NOTIFY activePromptChanged)
    Q_PROPERTY(int activePort READ activePort NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeKeyType READ activeKeyType NOTIFY activePromptChanged)
    Q_PROPERTY(QString activeFingerprint READ activeFingerprint NOTIFY activePromptChanged)
    Q_PROPERTY(bool activeKeyChanged READ activeKeyChanged NOTIFY activePromptChanged)

public:
    explicit PromptService(QObject* parent = nullptr);
    ~PromptService() override;

    /** @brief 声明当前是否存在可交互的 QML 展示宿主；为 false 时所有请求立即 fail-closed。 */
    void setUiPresenterAvailable(bool available);
    [[nodiscard]] bool uiPresenterAvailable() const noexcept { return _uiPresenterAvailable; }

    /**
     * @brief 发起 SSH 主机密钥确认请求（绑定原 transport 弱引用与 connectionGeneration）。
     * @param overrideRejectCallback 测试注入用（生产传空，走 transport->acceptHostKey/rejectHostKey）。
     */
    quint64 requestHostKeyDecision(
        const QString& paneId,
        TerminalSession* session,
        SshTransport* transport,
        const SshHostKeyInfo& info,
        int timeoutMs = 60000,
        std::function<void(bool)> overrideDecisionCallback = {});

    /** @brief 发起通用异步业务确认请求（NTQ-405 复用同一状态机）。 */
    quint64 requestConfirmation(
        const QString& paneId,
        const QString& title,
        const QString& message,
        std::function<void(bool)> onSettled,
        int timeoutMs = 60000);

    /** @brief 带自定义按钮文案与危险态的通用异步确认（用于覆盖、删除等业务提示）。 */
    quint64 requestConfirm(
        const QString& title,
        const QString& message,
        const QString& acceptLabel,
        const QString& rejectLabel,
        bool danger,
        std::function<void(bool)> onSettled,
        const QString& paneId = {},
        int timeoutMs = 60000);

    /**
     * @brief 发起仅含“确定”按钮的错误/提示通知（替代旧 Widgets 版 warn()）。
     *
     * 与确认请求共用同一队列，不会抢占正在展示的确认；无 UI 宿主时直接丢弃。
     */
    Q_INVOKABLE quint64 notify(const QString& title, const QString& message,
                               const QString& paneId = {});

    /** @brief QML 弹窗回传用户选择；非法/重复/过期 requestId 静默忽略。 */
    Q_INVOKABLE void respond(quint64 requestId, bool accepted);

    /** @brief 取消指定 pane 的所有未决请求（fail-closed）。 */
    void cancelForPane(const QString& paneId);

    /** @brief 取消指定 transport 的所有未决请求（fail-closed）。 */
    void cancelForTransport(ITransport* transport);

    [[nodiscard]] bool hasActivePrompt() const noexcept { return _activeRequestId != 0; }
    [[nodiscard]] quint64 activeRequestId() const noexcept { return _activeRequestId; }
    [[nodiscard]] bool activeIsHostKey() const noexcept;
    [[nodiscard]] QString activeTitle() const;
    [[nodiscard]] QString activeMessage() const;
    [[nodiscard]] QString activeAcceptLabel() const;
    [[nodiscard]] QString activeRejectLabel() const;
    [[nodiscard]] bool activeDanger() const noexcept;
    [[nodiscard]] bool activeIsNotice() const noexcept;
    [[nodiscard]] QString activeHost() const;
    [[nodiscard]] int activePort() const;
    [[nodiscard]] QString activeKeyType() const;
    [[nodiscard]] QString activeFingerprint() const;
    [[nodiscard]] bool activeKeyChanged() const;

    [[nodiscard]] int pendingCount() const noexcept { return static_cast<int>(_requests.size()); }

signals:
    void activePromptChanged();
    void requestSettled(quint64 requestId, bool accepted);

private:
    struct PendingRequest
    {
        quint64 requestId{0};
        QString paneId;
        bool isHostKey{false};
        bool isNotice{false};
        QString title;
        QString message;
        QString acceptLabel;
        QString rejectLabel;
        bool danger{false};
        SshHostKeyInfo hostKeyInfo;
        QPointer<TerminalSession> session;
        QPointer<SshTransport> sshTransport;
        ITransport* rawTransportKey{nullptr};
        quint64 connectionGeneration{0};
        std::function<void(bool)> callback;
        QTimer* timeoutTimer{nullptr};
        /// 主机密钥请求对原 transport 的断开/销毁监听，结算时断开，避免同一 transport 上累积。
        QMetaObject::Connection disconnectedConnection;
        QMetaObject::Connection destroyedConnection;
        bool settled{false};
    };

    void settleRequest(quint64 requestId, bool accepted, bool fromUser);
    void clearPendingFlagIfOwner(const PendingRequest& req);
    void selectNextActivePrompt();

    bool _uiPresenterAvailable{true};
    quint64 _nextRequestId{1};
    quint64 _activeRequestId{0};
    QHash<quint64, PendingRequest> _requests;
    QHash<ITransport*, quint64> _activeHostKeyReqByTransport;
};

} // namespace NovaTerm::Ui
