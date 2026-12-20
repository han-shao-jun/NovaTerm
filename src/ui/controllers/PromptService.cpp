#include "PromptService.h"

#include "session/TerminalSession.h"
#include "transport/SshTransport.h"

namespace NovaTerm::Ui {

PromptService::PromptService(QObject* parent)
    : QObject(parent)
{
}

PromptService::~PromptService()
{
    const auto ids = _requests.keys();
    for (quint64 id : ids)
        settleRequest(id, /*accepted=*/false, /*fromUser=*/false);
}

void PromptService::setUiPresenterAvailable(bool available)
{
    _uiPresenterAvailable = available;
    if (!available) {
        const auto ids = _requests.keys();
        for (quint64 id : ids)
            settleRequest(id, /*accepted=*/false, /*fromUser=*/false);
    }
}

quint64 PromptService::requestHostKeyDecision(
    const QString& paneId,
    TerminalSession* session,
    SshTransport* transport,
    const SshHostKeyInfo& info,
    int timeoutMs,
    std::function<void(bool)> overrideDecisionCallback)
{
    if (!transport)
        return 0;

    // 同一 transport 若存在旧代未决请求，先显式取消旧请求（不污染新请求标记）。
    cancelForTransport(transport);

    const quint64 reqId = _nextRequestId++;
    const quint64 gen = transport->connectionGeneration();

    // 立即设置等待标记，在确认完成前阻止 MCP 建立文件传输绑定。
    transport->setProperty("novatermHostKeyDecisionPending", true);
    _activeHostKeyReqByTransport.insert(transport, reqId);

    PendingRequest req;
    req.requestId = reqId;
    req.paneId = paneId;
    req.isHostKey = true;
    req.hostKeyInfo = info;
    req.acceptLabel = tr("Trust & Continue");
    req.rejectLabel = tr("Reject");
    req.danger = (info.status == SshHostKeyStatus::Changed);
    req.title = (info.status == SshHostKeyStatus::Changed)
        ? tr("SSH Host Key Changed")
        : tr("Verify SSH Host Key");
    req.message = (info.status == SshHostKeyStatus::Changed)
        ? tr("WARNING: Host key for %1:%2 has changed! Fingerprint: %3")
              .arg(info.host).arg(info.port).arg(info.fingerprint)
        : tr("First connection to %1:%2 (%3). Fingerprint: %4")
              .arg(info.host).arg(info.port).arg(info.keyType, info.fingerprint);
    req.session = session;
    req.sshTransport = transport;
    req.rawTransportKey = transport;
    req.connectionGeneration = gen;
    req.callback = std::move(overrideDecisionCallback);

    _requests.insert(reqId, req);

    // 无可用 UI 宿主时立即 fail-closed，解除 SSH 工作线程阻塞。
    if (!_uiPresenterAvailable) {
        settleRequest(reqId, /*accepted=*/false, /*fromUser=*/false);
        return reqId;
    }

    // 监听原 transport 断开/销毁，自动取消未决请求。
    PendingRequest& stored = _requests[reqId];
    stored.disconnectedConnection = connect(transport, &ITransport::disconnected, this, [this, reqId]() {
        if (_requests.contains(reqId))
            settleRequest(reqId, /*accepted=*/false, /*fromUser=*/false);
    });
    stored.destroyedConnection = connect(transport, &QObject::destroyed, this, [this, reqId]() {
        if (_requests.contains(reqId))
            settleRequest(reqId, /*accepted=*/false, /*fromUser=*/false);
    });

    if (timeoutMs > 0) {
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        timer->setInterval(timeoutMs);
        connect(timer, &QTimer::timeout, this, [this, reqId]() {
            if (_requests.contains(reqId))
                settleRequest(reqId, /*accepted=*/false, /*fromUser=*/false);
        });
        _requests[reqId].timeoutTimer = timer;
        timer->start();
    }

    if (_activeRequestId == 0) {
        _activeRequestId = reqId;
        emit activePromptChanged();
    }
    return reqId;
}

quint64 PromptService::requestConfirmation(
    const QString& paneId,
    const QString& title,
    const QString& message,
    std::function<void(bool)> onSettled,
    int timeoutMs)
{
    return requestConfirm(
        title, message, tr("Confirm"), tr("Cancel"), /*danger=*/false,
        std::move(onSettled), paneId, timeoutMs);
}

quint64 PromptService::requestConfirm(
    const QString& title,
    const QString& message,
    const QString& acceptLabel,
    const QString& rejectLabel,
    bool danger,
    std::function<void(bool)> onSettled,
    const QString& paneId,
    int timeoutMs)
{
    const quint64 reqId = _nextRequestId++;
    PendingRequest req;
    req.requestId = reqId;
    req.paneId = paneId;
    req.isHostKey = false;
    req.title = title;
    req.message = message;
    req.acceptLabel = acceptLabel.isEmpty() ? tr("Confirm") : acceptLabel;
    req.rejectLabel = rejectLabel.isEmpty() ? tr("Cancel") : rejectLabel;
    req.danger = danger;
    req.callback = std::move(onSettled);
    _requests.insert(reqId, req);

    if (!_uiPresenterAvailable) {
        settleRequest(reqId, /*accepted=*/false, /*fromUser=*/false);
        return reqId;
    }

    if (timeoutMs > 0) {
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        timer->setInterval(timeoutMs);
        connect(timer, &QTimer::timeout, this, [this, reqId]() {
            if (_requests.contains(reqId))
                settleRequest(reqId, /*accepted=*/false, /*fromUser=*/false);
        });
        _requests[reqId].timeoutTimer = timer;
        timer->start();
    }

    if (_activeRequestId == 0) {
        _activeRequestId = reqId;
        emit activePromptChanged();
    }
    return reqId;
}

quint64 PromptService::notify(const QString& title, const QString& message, const QString& paneId)
{
    // 通知无需用户决策，不设超时，等待用户关闭。
    const quint64 reqId = requestConfirm(title, message, tr("OK"), QString{}, /*danger=*/true,
                                         {}, paneId, /*timeoutMs=*/0);
    const auto it = _requests.find(reqId);
    if (it != _requests.end()) {
        it.value().isNotice = true;
        if (_activeRequestId == reqId)
            emit activePromptChanged();
    }
    return reqId;
}

void PromptService::respond(quint64 requestId, bool accepted)
{
    if (!_requests.contains(requestId))
        return;
    settleRequest(requestId, accepted, /*fromUser=*/true);
}

void PromptService::cancelForPane(const QString& paneId)
{
    QList<quint64> toCancel;
    for (auto it = _requests.cbegin(); it != _requests.cend(); ++it) {
        if (it.value().paneId == paneId)
            toCancel.push_back(it.key());
    }
    for (quint64 id : toCancel)
        settleRequest(id, /*accepted=*/false, /*fromUser=*/false);
}

void PromptService::cancelForTransport(ITransport* transport)
{
    if (!transport)
        return;
    QList<quint64> toCancel;
    for (auto it = _requests.cbegin(); it != _requests.cend(); ++it) {
        if (it.value().rawTransportKey == transport)
            toCancel.push_back(it.key());
    }
    for (quint64 id : toCancel)
        settleRequest(id, /*accepted=*/false, /*fromUser=*/false);
}

void PromptService::clearPendingFlagIfOwner(const PendingRequest& req)
{
    if (!req.isHostKey || !req.rawTransportKey)
        return;
    auto it = _activeHostKeyReqByTransport.find(req.rawTransportKey);
    if (it != _activeHostKeyReqByTransport.end() && it.value() == req.requestId) {
        _activeHostKeyReqByTransport.erase(it);
        if (req.sshTransport)
            req.sshTransport->setProperty("novatermHostKeyDecisionPending", false);
    }
}

void PromptService::settleRequest(quint64 requestId, bool accepted, bool /*fromUser*/)
{
    auto it = _requests.find(requestId);
    if (it == _requests.end())
        return;

    PendingRequest req = std::move(it.value());
    _requests.erase(it);

    if (req.settled)
        return;
    req.settled = true;

    // 结算后不再需要监听原 transport，断开以免连接随重复握手累积。
    QObject::disconnect(req.disconnectedConnection);
    QObject::disconnect(req.destroyedConnection);

    if (req.timeoutTimer) {
        req.timeoutTimer->stop();
        req.timeoutTimer->deleteLater();
        req.timeoutTimer = nullptr;
    }

    // 仅所属活动请求可清除 novatermHostKeyDecisionPending。
    clearPendingFlagIfOwner(req);

    bool effectiveAccepted = accepted;
    if (req.isHostKey) {
        // 核对原对象存活、当前会话绑定与 connectionGeneration 一致；
        // 不一致时绝不批准，亦不触碰新握手。
        const bool transportAlive = !req.sshTransport.isNull();
        const bool generationMatches = transportAlive
            && (req.sshTransport->connectionGeneration() == req.connectionGeneration);
        const bool sessionBindingMatches = !req.session
            || (req.session->transport() == req.sshTransport.data());

        if (!transportAlive || !generationMatches || !sessionBindingMatches) {
            effectiveAccepted = false;
        }

        if (req.callback) {
            req.callback(effectiveAccepted);
        } else if (transportAlive && generationMatches) {
            if (effectiveAccepted)
                req.sshTransport->acceptHostKey();
            else
                req.sshTransport->rejectHostKey();
        }
    } else if (req.callback) {
        req.callback(effectiveAccepted);
    }

    if (_activeRequestId == requestId) {
        _activeRequestId = 0;
        selectNextActivePrompt();
        emit activePromptChanged();
    }

    emit requestSettled(requestId, effectiveAccepted);
}

void PromptService::selectNextActivePrompt()
{
    if (_requests.isEmpty()) {
        _activeRequestId = 0;
        return;
    }
    quint64 smallest = 0;
    for (auto it = _requests.cbegin(); it != _requests.cend(); ++it) {
        if (smallest == 0 || it.key() < smallest)
            smallest = it.key();
    }
    _activeRequestId = smallest;
}

bool PromptService::activeIsHostKey() const noexcept
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() && it.value().isHostKey;
}

QString PromptService::activeTitle() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().title : QString();
}

QString PromptService::activeMessage() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().message : QString();
}

QString PromptService::activeAcceptLabel() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().acceptLabel : tr("Confirm");
}

QString PromptService::activeRejectLabel() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().rejectLabel : tr("Cancel");
}

bool PromptService::activeDanger() const noexcept
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() && it.value().danger;
}

bool PromptService::activeIsNotice() const noexcept
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() && it.value().isNotice;
}

QString PromptService::activeHost() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().hostKeyInfo.host : QString();
}

int PromptService::activePort() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? int(it.value().hostKeyInfo.port) : 0;
}

QString PromptService::activeKeyType() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().hostKeyInfo.keyType : QString();
}

QString PromptService::activeFingerprint() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() ? it.value().hostKeyInfo.fingerprint : QString();
}

bool PromptService::activeKeyChanged() const
{
    const auto it = _requests.constFind(_activeRequestId);
    return it != _requests.cend() && it.value().hostKeyInfo.status == SshHostKeyStatus::Changed;
}

} // namespace NovaTerm::Ui
