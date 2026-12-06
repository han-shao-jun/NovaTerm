/** @file McpService.cpp
 *  @brief 有界 MCP 请求处理；所有 Session 访问均位于 GUI 线程。
 */
#include "McpService.h"
#include "SerialFileTransfers.h"
#include "FileTransfers.h"
#include "UploadConfirmations.h"
#include "transport/SshTransport.h"
#include "transport/SerialTransport.h"
#include "CapabilityAdmission.h"
#include "capabilities/CapabilityAuthorization.h"
#include "capabilities/CapabilityDispatcher.h"
#include "TerminalInteraction.h"
#include "McpProtocol.h"
#include "protocol/ToolCodec.h"
#include "protocol/ToolDeadline.h"
#include "HistoryCapabilityAdapter.h"
#include "CapabilityAdapter.h"
#include "LogReadAdapter.h"
#include "TerminalClearAdapter.h"
#include "TerminalTextWait.h"
#include "TerminalTasks.h"
#include "application/CaptureStore.h"
#include "ObservationService.h"
#include "application/RequestScheduler.h"
#include "tasks/ReadUseCases.h"
#include "protocol/BackendEvents.h"
#include "HttpMcpEndpoint.h"
#include "session/SessionTerminalController.h"
#include "core/ThreadNaming.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QAbstractSocket>
#include <QHostAddress>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QPointer>
#include <QScopedValueRollback>
#include <QRunnable>
#include <QThreadPool>
#include <QTimer>
#include <QTimeZone>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <type_traits>
#include <utility>
#include <map>
#include <mutex>

#ifndef NOVATERM_VERSION
#define NOVATERM_VERSION "0.2.30"
#endif

namespace NovaTerm::Mcp {
namespace {
QString utcNow() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
QString requestKey(const QString& connection, const QString& id) { return connection + '/' + id; }
QJsonObject error(const char* code, bool retryable = false, int retryAfter = 0)
{
    return failure(QString::fromLatin1(code), QString::fromLatin1(code), retryable, retryAfter);
}
} // namespace

class Service::Impl
{
public:
    struct Connection {
        QString client;
        QByteArray key;
        Capabilities::TrustedPrincipal principal;
    };
    struct SearchMailbox {
        SearchMailbox(Service* service, Impl* ownerImpl) : receiver(service), impl(ownerImpl) {}
        std::mutex mutex;
        Service* receiver;
        Impl* impl;
    };
    struct PendingRequest {
        QString connection, id, tool;
        ToolCall call;
        QString receiptInputToken; ///< 入队前捕获的终端输入身份。
        template<class Request> const Request* get() const { return std::get_if<Request>(&call); }
        const ToolRequest& terminalRequest() const { return std::get<ToolRequest>(call); }
        qint64 deadline{0}, created{0};
        qint64 snapshotDeadline{0};
        quint64 snapshotGeneration{0};
        std::optional<Capabilities::InvocationContext> invocation;
        std::optional<Capabilities::InvocationLease> lease;
        std::shared_ptr<std::atomic<bool>> cancelled{std::make_shared<std::atomic<bool>>(false)};
    };
    PendingRequest* findRequest(const QString& key) const {
        const auto found = requests.find(key);
        return found == requests.end() ? nullptr : found->second.get();
    }
    static std::optional<SessionReference> referenceOf(const PendingRequest& pending)
    {
        if (const auto* tool = std::get_if<ToolRequest>(&pending.call)) {
            return sessionReference(*tool);
        }
        if (const auto* waitText = std::get_if<WaitTextRequest>(&pending.call)) {
            return SessionReference{waitText->session, waitText->epoch};
        }
        if (const auto* clear = std::get_if<ClearRequest>(&pending.call)) {
            return SessionReference{clear->session, clear->epoch};
        }
        if (const auto* task = std::get_if<TerminalTaskRequest>(&pending.call)) {
            if (const auto* start = std::get_if<StartTerminalTaskRequest>(task)) {
                return SessionReference{start->session, start->epoch};
            }
            if (const auto* query = std::get_if<QueryTerminalTaskRequest>(task)) {
                return SessionReference{query->session, query->epoch};
            }
            const auto& stop = std::get<StopTerminalTaskRequest>(*task);
            return SessionReference{stop.session, stop.epoch};
        }
        // 文件传输和历史读取使用各自的资源绑定与授权。
        return std::nullopt;
    }

    std::unique_ptr<PendingRequest> takeRequest(const QString& key) {
        const auto found = requests.find(key);
        if (found == requests.end()) return {};
        auto request = std::move(found->second);
        requests.erase(found);
        return request;
    }
    QStringList requestKeys() const {
        QStringList keys;
        for (const auto& item : requests) keys.append(item.first);
        return keys;
    }

    Impl(Service* owner, QString stateDir, QString runtimeDir, std::unique_ptr<CredentialStore> credentials, quint16 port,
         QString listenAddressValue, std::shared_ptr<Resources::ResourceSharingService> resources)
        : q(owner), stateDirectory(stateDir.isEmpty() ? dataDirectory() : std::move(stateDir)),
          instanceDirectory(runtimeDir.isEmpty() ? runtimeDirectory() : std::move(runtimeDir)),
          access(stateDirectory, std::move(credentials), owner),
          sessions(owner), history(access, resources ? std::move(resources) : makeResourceSharingService(access), owner),
          io(HttpMcpEndpoint::Backend{
              [this](const QByteArray& token) { return access.authenticate(token); },
              [this](const QString& id, const QString& client) {
                  if (connections.size() >= MaxClients) return false;
                  Connection connection;
                  connection.client = client;
                  connection.key = randomBytes();
                  connection.principal = capabilityAuthorization.trust(
                      Capabilities::PrincipalId{client}, Capabilities::EntryKind::Mcp);
                  if (auto existing = connections.find(id); existing != connections.end())
                      existing->principal.close();
                  connections.insert(id, std::move(connection));
                  emit q->changed();
                  return true;
              },
              [this](const QString& id, const BackendEvent& event) { receive(id, event); },
              [this](const QString& id) { disconnect(id); }
          }, owner)
    {
        clock.start();
        history.bindDispatcher(capabilityDispatcher);
        terminal = std::make_unique<TerminalInteraction>(&access, &sessions, &observation, capabilityDispatcher, owner);
        terminal->onChanged = [this] { emit q->changed(); };
        instance = newId();
        clears = std::make_unique<TerminalClearAdapter>(access, sessions, instance, logCursorKey, owner);
        textWaits = std::make_unique<TerminalTextWait>(access, sessions, observation, instance, logCursorKey, owner);
        terminalTasks = std::make_unique<TerminalTasks>(access, sessions, *terminal, instance, logCursorKey, owner);
        fileTransfers = std::make_unique<FileTransfers>(access, sessions, instance, owner);
        serialFileTransfers = std::make_unique<SerialFileTransfers>(access, sessions, instance, owner);
        uploadConfirmations = std::make_unique<UploadConfirmations>(stateDirectory);
        listenPort = port;
        {
            const auto requested = listenAddressValue.trimmed();
            const QHostAddress parsed(requested);
            listenAddress = requested.isEmpty() || (!parsed.isNull() && parsed.isLoopback())
                ? QStringLiteral("127.0.0.1") : requested;
        }
        timer.setInterval(100);
        QObject::connect(&timer, &QTimer::timeout, q, [this] { expireJobs(); });
        QObject::connect(&io, &HttpMcpEndpoint::listening, q, [this](bool ok, const QString& url) {
            if (!started) return;
            listening = ok;
            address = ok ? url : QString{};
            loopbackAddress.clear();
            if (ok) {
                const auto port = QUrl(url).port();
                loopbackAddress = QStringLiteral("http://127.0.0.1:%1/mcp").arg(port);
                ok = writePrivateJson(manifestPath(), {{"instanceId", instance},
                    {"pid", QString::number(QCoreApplication::applicationPid())},
                    {"startedAt", utcNow()}, {"applicationVersion", NOVATERM_VERSION},
                    {"transport", "streamable-http"}, {"endpoint", address}});
            }
            status = ok ? QStringLiteral("Listening") : QStringLiteral("HTTP startup failed");
            if (!ok) { listening = false; address.clear(); loopbackAddress.clear(); io.stop(); }
            emit q->changed();
        });
        QObject::connect(&access, &AccessStore::changed, q, [this] {
            initializeSessionDefaults();
            updateEnabled();
            emit q->changed();
        });
        QObject::connect(&access, &AccessStore::revoked, q,
            [this](const QString& client, const QString& session) { revoke(client, session); });
        QObject::connect(&sessions, &SessionDirectory::changed, q, [this] {
            initializeSessionDefaults();
            if (!checkingSessionState) {
                QScopedValueRollback<bool> checking(checkingSessionState, true);
                const auto pendingKeys = requestKeys();
                for (const auto& key : pendingKeys) {
                    auto* pending = findRequest(key);
                    if (!pending) continue;
                    if (pending->tool != QStringLiteral("novaterm_clear_terminal"))
                        continue;
                    const auto reference = referenceOf(*pending);
                    if (!reference)
                        continue;
                    const auto entry = sessions.find(reference->session.str());
                    if (!entry || entry->state != SessionState::Running)
                        cancel(key, error("SESSION_NOT_READY"), true);
                }
            }
            emit q->changed();
        });
        QObject::connect(&sessions, &SessionDirectory::invalidated, q, [this](const QString& id) {
            observation.removeSession(id);
            // invalidated 也会在重连/换代时发出，此时读取授权应按 attachment 保留；
            // 只有目录中已不存在该会话才真正回收授权行。
            if (!sessions.find(id)) access.removeSessionGrant(id);
            const auto jobsCopy = requestKeys();
            for (const auto& key : jobsCopy) {
                auto* pending = findRequest(key);
                if (!pending) continue;
                const auto reference = referenceOf(*pending);
                if (reference && reference->session.str() == id)
                    cancel(key, error("STALE_SESSION_EPOCH"), true);
            }
        });
        initializeSessionDefaults();
        updateEnabled();
    }

    void initializeSessionDefaults()
    {
        if (initializingDefaults || !access.enabled()) return;
        const QScopedValueRollback<bool> initializing(initializingDefaults, true);
        for (const auto& entry : sessions.entries())
            static_cast<void>(access.initializeSessionDefaults(entry));
    }

    QString manifestPath() const { return QDir(instanceDirectory).filePath(instance + ".json"); }
    void updateEnabled()
    {
        if (!access.enabled()) { stop(); status = "Disabled"; return; }
        if (!started) {
            if (!secureDirectory(instanceDirectory)) { status = "Cannot secure HTTP endpoint directory"; return; }
            // 关闭入口会收口任务 owner。再次启用建立新索引，不自动恢复旧输入。
            terminalTasks = std::make_unique<TerminalTasks>(access, sessions, *terminal, instance, logCursorKey, q);
            started = true;
            status = "Starting";
            io.start(listenPort, listenAddress == QStringLiteral("127.0.0.1")
                ? QString{} : listenAddress);
        }
    }
    void stop()
    {
        if (uploadConfirmations) uploadConfirmations->invalidate();
        if (serialFileTransfers) serialFileTransfers->stop();
        if (terminalTasks) terminalTasks->stop();
        if (textWaits) textWaits->revoke({}, {});
        if (terminal) terminal->revoke({}, {});
        started = listening = false;
        address.clear();
        const auto connectionIds = connections.keys();
        for (const auto& id : connectionIds)
            disconnect(id);
        fileTransfers->stop();
        io.stop();
        QFile::remove(manifestPath());
        timer.stop();
        started = listening = false;
        if (searchMailbox) {
            const std::lock_guard<std::mutex> lock(searchMailbox->mutex);
            searchMailbox->receiver = nullptr;
            searchMailbox->impl = nullptr;
        }
        searchMailbox.reset();
        if (workers) {
            workers->clear();
            // GUI不等待文件/计算线程退出；worker只持有值和已关闭的投递邮箱。
            auto retiring = std::move(workers);
            QThreadPool::globalInstance()->start(QRunnable::create(
                [pool = retiring.release()] {
                    const std::unique_ptr<QThreadPool> owner(pool);
                    owner->waitForDone();
                }));
        }
    }

    void receive(const QString& connectionId, const BackendEvent& event)
    {
        auto connection = connections.find(connectionId);
        if (connection == connections.end()) { io.closeConnection(connectionId); return; }
        const auto id = std::visit([](const auto& value) { return value.id; }, event);
        if (id.isEmpty() || id.size() > 64) { io.closeConnection(connectionId); return; }
        if (std::get_if<BackendCancel>(&event)) {
            const auto pending = findRequest(requestKey(connectionId, id));
            if (pending) cancel(requestKey(connectionId, id), {}, false);
            return;
        }
        const auto& request = std::get<BackendCall>(event).request;
        const auto* historyCall = std::get_if<HistoryToolRequest>(&request);
        const auto* taskCall = std::get_if<TerminalTaskRequest>(&request);
        if (findRequest(requestKey(connectionId, id))) {
            io.closeConnection(connectionId);
            return;
        }
        const auto name = ToolCodec::toolName(request);
        ++requestCount;
        if (scheduler.queueFull(connectionId)) {
            ++rejectedCount;
            send(connectionId, id, error("BUSY", true, 250));
            return;
        }
        auto requestOwner = std::make_unique<PendingRequest>();
        auto* pending = requestOwner.get();
        pending->connection = connectionId;
        pending->id = id;
        pending->tool = name;
        pending->call = request;
        // 与 wire 共用同一张期限表；执行侧取业务期限，wire 侧取加过余量的值。
        pending->deadline = clock.elapsed() + toolDeadline(request).business.count();
        pending->created = clock.elapsed();
        Capabilities::ResourceBinding resource{Capabilities::DirectoryBinding{}};
        if (const auto reference = referenceOf(*pending)) {
            const auto entry = sessions.find(reference->session.str());
            if (entry && entry->epoch == reference->epoch.str())
                resource = capabilityBinding(access.grantSnapshot(ClientId{connection->client}, *entry).binding);
        }
        if (historyCall) resource = history.binding(*historyCall);
        const auto version = historyCall ? history.accessVersion(connection->client, resource) : access.version(connection->client);
        pending->invocation = capabilityAuthorization.context(
            connection->principal, std::move(resource),
            version, Capabilities::OperationId{newId()},
            Capabilities::Clock::now() + std::chrono::milliseconds(pending->deadline - clock.elapsed()));
        bool directInput = false;
        if (taskCall) {
            if (const auto* start = std::get_if<StartTerminalTaskRequest>(taskCall)) {
                directInput = start->inputToken.isEmpty();
            }
        } else if (const auto* terminalCall = pending->get<ToolRequest>()) {
            if (const auto* interact = std::get_if<InteractTerminalRequest>(terminalCall)) {
                directInput = interact->inputToken.isEmpty();
            } else if (const auto* elevation = std::get_if<RequestElevationRequest>(terminalCall)) {
                directInput = elevation->inputToken.isEmpty();
            }
        }
        if (directInput) {
            const auto reference = referenceOf(*pending);
            if (!reference) { send(connectionId, id, error("SESSION_NOT_AVAILABLE")); return; }
            const auto captured = terminal->captureInputGuard(connection->client, *reference);
            if (const auto* failure = errorIfAny(captured)) {
                send(connectionId, id, ToolCodec::encodeFailure(*failure)); return;
            }
            pending->receiptInputToken = std::get<QString>(captured);
        }
        requests.emplace(requestKey(connectionId, id), std::move(requestOwner));
        peakRequests = (std::max)(peakRequests, qsizetype(requests.size()));
        if (scheduler.enqueue(connectionId, id, [this, key=requestKey(connectionId, id)] { if (auto* pending = findRequest(key)) execute(pending); })
            != RequestScheduler::Admission::Accepted) {
            requests.erase(requestKey(connectionId, id));
            ++rejectedCount;
            send(connectionId, id, error("BUSY", true, 250));
            return;
        }
        timer.setInterval(100);
        timer.start();
        schedule();
    }

    void schedule()
    {
        if (scheduled)
            return;
        scheduled = true;
        QTimer::singleShot(0, q, [this] {
            scheduled = false;
            for (auto& delivery : scheduler.takeReady()) {
                const auto pending = findRequest(requestKey(delivery.peer, delivery.request));
                if (!pending || *pending->cancelled)
                    continue;
                delivery.run();
            }
            if (scheduler.hasReady())
                schedule();
        });
    }

    void send(const QString& connection, const QString& id, QJsonObject payload)
    {
        QJsonObject packet{{"op", "result"}, {"id", id}, {"payload", payload}};
        // wire 统一编码最终 RPC 并核验上限；内部 DTO 不再重复序列化。
        if (!io.send(connection, packet)) {
            io.closeConnection(connection);
            disconnect(connection);
        }
    }
    void finishRequest(std::unique_ptr<PendingRequest> pending, QJsonObject payload, bool reply)
    {
        const auto key = requestKey(pending->connection, pending->id);
        terminal->cancel(key);
        clears->cancel(key);
        textWaits->discard(key);
        terminalTasks->cancel(key);
        if (!*pending->cancelled) {
            if (const auto reference = referenceOf(*pending)) {
                const auto entry = sessions.find(reference->session.str());
                const auto client = connections.value(pending->connection).client;
                if (!entry || !access.canRead(client, *entry)) payload = error("SESSION_NOT_AVAILABLE");
                else if (entry->epoch != reference->epoch.str()) payload = error("STALE_SESSION_EPOCH");
            }
        }
        if (pending->lease && !pending->lease->finish() && !*pending->cancelled)
            payload = error("SESSION_NOT_AVAILABLE");
        scheduler.complete(pending->connection, pending->id);
        ++completedCount;
        maximumRequestMs = (std::max)(maximumRequestMs, clock.elapsed() - pending->created);
        if (reply && !payload.isEmpty() && connections.contains(pending->connection))
            send(pending->connection, pending->id, std::move(payload));
        if (requests.empty()) {
            if (observation.captures().size() == 0) timer.stop();
            else { timer.setInterval(1000); timer.start(); }
        }
        schedule();
    }
    void complete(const QString& key, QJsonObject payload)
    {
        if (auto owned = takeRequest(key))
            finishRequest(std::move(owned), std::move(payload), true);
    }
    void completeObservationRead(const QString& key, QJsonObject payload)
    {
        const auto* pending = findRequest(key);
        if (!pending) return;
        const auto failure = payload.value("error").toObject();
        const auto remaining = pending->snapshotDeadline - clock.elapsed();
        if (remaining <= 0 || failure.value("code") != "BUSY"
            || failure.value("message") != QLatin1String(SnapshotNotReadyMessage)) {
            complete(key, std::move(payload));
            return;
        }
        // 只重试已受理的只读采样。取消或断流后不再重入业务入口。
        const auto cancelled = pending->cancelled;
        const auto delay = std::min(std::chrono::milliseconds{remaining}, Budget::SnapshotRetryInterval);
        QTimer::singleShot(delay, q, [this, key, cancelled] {
            if (auto* current = findRequest(key); current && current->cancelled == cancelled && !*cancelled)
                execute(current);
        });
    }
    void cancel(const QString& key, QJsonObject payload, bool reply)
    {
        auto owned = takeRequest(key);
        if (!owned) return;
        *owned->cancelled = true;
        if (owned->invocation)
            capabilityDispatcher.cancel(owned->invocation->principal, owned->invocation->operation);
        scheduler.cancel(owned->connection, owned->id);
        ++cancelledCount;
        finishRequest(std::move(owned), std::move(payload), reply);
    }
    void disconnect(const QString& connection)
    {
        if (uploadConfirmations) uploadConfirmations->disconnect(connection);
        serialFileTransfers->disconnect(connection);
        fileTransfers->disconnect(connection);
        const auto copy = requestKeys();
        for (const auto& key : copy) {
            auto* pending = findRequest(key);
            if (!pending) continue;
            if (pending->connection == connection)
                cancel(key, {}, false);
        }
        scheduler.removePeer(connection);
        if (auto it = connections.find(connection); it != connections.end()) {
            it->principal.close();
            connections.erase(it);
        }
        observation.captures().removeConnection(connection);
        emit q->changed();
    }
    void revoke(const QString& client, const QString& session)
    {
        if (terminal) terminal->revoke(client, session);
        if (textWaits) textWaits->revoke(client, session);
        if (terminalTasks) terminalTasks->revoke(client, session);
        const auto ids = connections.keys();
        for (const auto& id : ids) {
            if (!client.isEmpty() && connections.value(id).client != client)
                continue;
            if (session.isEmpty()) {
                io.closeConnection(id);
                disconnect(id);
            } else {
                const auto copy = requestKeys();
                for (const auto& key : copy) {
                    auto* pending = findRequest(key);
                    if (!pending) continue;
                    const auto reference = referenceOf(*pending);
                    if (pending->connection == id && reference && reference->session.str() == session)
                        cancel(key, error("SESSION_NOT_AVAILABLE"), true);
                }
                observation.captures().removeConnectionSession(id, session);
            }
        }
    }
    void expireJobs()
    {
        for (const auto& key : requestKeys()) {
            auto* pending = findRequest(key);
            if (!pending || pending->deadline > clock.elapsed()) continue;
            cancel(key, error("DEADLINE_EXCEEDED"), true);
        }
        cleanup();
        if (requests.empty()) {
            if (observation.captures().size() == 0) timer.stop();
            else timer.setInterval(1000);
        }
    }
    void cleanup()
    {
        observation.captures().sweep(clock.elapsed());
    }

    bool admit(PendingRequest* pending)
    {
        if (!pending->invocation) { complete(requestKey(pending->connection, pending->id), error("SESSION_NOT_AVAILABLE")); return false; }
        const auto definition = capabilityRegistry.findByMcpTool(pending->tool);
        if (!definition) { complete(requestKey(pending->connection, pending->id), error("SESSION_NOT_AVAILABLE")); return false; }
        auto result = capabilityDispatcher.admit(definition->id, *pending->invocation);
        if (const auto* reason = std::get_if<Capabilities::Rejection>(&result)) {
            complete(requestKey(pending->connection, pending->id),
                ToolCodec::encodeFailure(capabilityError(*reason)));
            return false;
        }
        pending->lease = std::move(std::get<Capabilities::InvocationLease>(result));
        return true;
    }

    std::optional<UploadConfirmations::Intent> uploadIntent(const QString& client, const QString& connection,
        const SessionReference& reference, const QString& local, const QString& remote,
        const QString& operation, bool serial, bool overwrite)
    {
        UploadConfirmations::Intent intent;
        intent.client = client; intent.identity = QString::number(access.identityVersion(client));
        intent.memoryIdentity = QString::number(access.tokenEpoch());
        intent.connection = connection; intent.sessionId = reference.session.str(); intent.epoch = reference.epoch.str();
        intent.localPath = local; intent.remotePath = remote; intent.operationId = operation;
        intent.protocol = serial ? "zmodem" : "sftp"; intent.overwrite = overwrite;
        SessionBinding binding;
        if (serial) {
            const auto live = SerialFileTransfers::liveBinding(sessions, reference.session.str());
            if (!live || live->connection.epoch != reference.epoch) return std::nullopt;
            binding = live->connection;
            intent.binding = live->configDigest + '/' + QString::number(live->ioGeneration);
            intent.targetKey = "serial/" + live->configDigest;
        } else {
            const auto live = FileTransfers::liveBinding(sessions, reference.session.str());
            if (!live || live->epoch != reference.epoch) return std::nullopt;
            binding = *live;
        }
        const auto entry = sessions.find(reference.session.str());
        if (!entry || entry->epoch != reference.epoch.str()) return std::nullopt;
        if (serial) {
            const auto* transport = qobject_cast<SerialTransport*>(entry->transport.data());
            if (!transport) return std::nullopt;
            intent.target = transport->config().portName + " (ZMODEM)";
        } else {
            const auto* transport = qobject_cast<SshTransport*>(entry->transport.data());
            if (!transport) return std::nullopt;
            const auto& config = transport->sessionConfig();
            intent.target = config.username + '@' + config.host + ':' + QString::number(config.port);
            const QJsonArray target{config.host, int(config.port), config.username, transport->serverHostKeyFingerprint()};
            intent.targetKey = QString::fromUtf8(QJsonDocument(target).toJson(QJsonDocument::Compact));
        }
        intent.binding += '/' + binding.attachment.str() + '/' + QString::number(binding.generation.value())
            + '/' + binding.targetFingerprint.value_or(QString{});
        if (!access.enabled() || access.identityVersion(client) != intent.identity.toULongLong()) return std::nullopt;
        return intent;
    }
    bool confirmUpload(const QString& key, const std::optional<UploadConfirmations::Intent>& intent,
        const QString& token, std::optional<bool> confirmed)
    {
        if (!intent) {
            complete(key, error("SESSION_NOT_AVAILABLE"));
            return false;
        }
        const auto decision = uploadConfirmations->check(*intent, token, confirmed);
        if (decision.allowed)
            return true;
        auto reply = decision.reply;
        if (reply.value("ok").toBool()) {
            auto data = reply.value("data").toObject();
            data.insert("instanceId", instance);
            reply.insert("data", data);
        }
        complete(key, std::move(reply));
        return false;
    }

    void completeTransferResult(const QString& key, const Result<QJsonObject>& result)
    {
        if (const auto* failed = std::get_if<Error>(&result))
            complete(key, ToolCodec::encodeFailure(*failed));
        else
            complete(key, success(std::get<QJsonObject>(result)));
    }

    void executeSerialFileTransfer(PendingRequest* pending, const QString& key,
                                   const Connection& connection)
    {
        if (!admit(pending))
            return;
        const auto& request = *pending->get<SerialFileTransferRequest>();
        if (const auto prior = serialFileTransfers->replay(
                connection.client, access.identityVersion(connection.client), request)) {
            completeTransferResult(key, *prior);
            return;
        }
        if (const auto* upload = std::get_if<StartSerialFileUploadRequest>(&request)) {
            const auto saved = *upload;
            const auto intent = uploadIntent(connection.client, pending->connection, saved.reference,
                saved.localPath, saved.remoteName, saved.operationId, true, false);
            if (!findRequest(key) || !confirmUpload(key, intent, saved.confirmationToken, saved.confirmed))
                return;
            pending = findRequest(key);
            if (!pending)
                return;
        }
        const auto result = serialFileTransfers->call(
            connection.client, access.identityVersion(connection.client),
            pending->connection, *pending->get<SerialFileTransferRequest>());
        completeTransferResult(key, result);
    }

    void executeFileTransfer(PendingRequest* pending, const QString& key,
                             const Connection& connection)
    {
        if (!admit(pending))
            return;
        const auto& request = *pending->get<FileTransferRequest>();
        if (const auto prior = fileTransfers->replay(
                connection.client, access.identityVersion(connection.client), request)) {
            completeTransferResult(key, *prior);
            return;
        }
        if (const auto* upload = std::get_if<StartFileUploadRequest>(&request)) {
            const auto saved = *upload;
            const auto intent = uploadIntent(connection.client, pending->connection, saved.reference,
                saved.localPath, saved.remotePath, saved.operationId, false, saved.overwrite);
            if (!findRequest(key) || !confirmUpload(key, intent, saved.confirmationToken, saved.confirmed))
                return;
            pending = findRequest(key);
            if (!pending)
                return;
        }
        const auto result = fileTransfers->call(
            connection.client, access.identityVersion(connection.client),
            pending->connection, *pending->get<FileTransferRequest>());
        completeTransferResult(key, result);
    }

    bool shouldUseObservation(const ToolRequest& request, const QString& client) const
    {
        if (std::holds_alternative<InteractTerminalRequest>(request)
            || std::holds_alternative<RequestElevationRequest>(request)) {
            return true;
        }
        if (const auto* read = std::get_if<ReadContextRequest>(&request)) {
            return read->source != ContextSource::Log
                && (read->projection.has_value()
                    || read->wait.has_value()
                    || read->waitFor.has_value()
                    || read->expandToken.has_value()
                    || terminal->ownsCursor(client, read->sinceToken.value_or(QString{})));
        }
        return false;
    }

    void execute(PendingRequest* pending)
    {
        const auto key = requestKey(pending->connection, pending->id);
        cleanup();
        pending = findRequest(key);
        if (!pending)
            return;
        if (pending->deadline <= clock.elapsed()) {
            complete(key, error("DEADLINE_EXCEEDED"));
            return;
        }
        const auto connection = connections.value(pending->connection);
        if (!access.enabled()) {
            complete(key, error("MCP_DISABLED"));
            return;
        }
        if (pending->get<SerialFileTransferRequest>()) {
            executeSerialFileTransfer(pending, key, connection);
            return;
        }
        if (pending->get<FileTransferRequest>()) {
            executeFileTransfer(pending, key, connection);
            return;
        }
        if (pending->get<HistoryToolRequest>()) {
            const QPointer<Service> guard(q);
            history.call(*pending->get<HistoryToolRequest>(), *pending->invocation,
                         pending->cancelled, [this, guard, key](QJsonObject result) {
                if (guard)
                    complete(key, std::move(result));
            });
            return;
        }
        if (const auto* terminalRequest = pending->get<ToolRequest>();
            terminalRequest && std::holds_alternative<ListSessionsRequest>(*terminalRequest)) {
            listSessions(pending);
            return;
        }

        const auto reference = referenceOf(*pending);
        if (!reference) {
            complete(key, error("INVALID_ARGUMENT"));
            return;
        }
        const auto entry = sessions.find(reference->session.str());
        pending = findRequest(key);
        if (!pending)
            return;
        const auto* terminalRequest = pending->get<ToolRequest>();
        const auto* readRequest = terminalRequest ? std::get_if<ReadContextRequest>(terminalRequest) : nullptr;
        const bool readsLog = readRequest && readRequest->source == ContextSource::Log;
        if (!entry || (!connectedSession(*entry) && !(readsLog && retainedLogSession(*entry)))
            || !access.canRead(connection.client, *entry)) {
            complete(key, error("SESSION_NOT_AVAILABLE"));
            return;
        }
        if (entry->epoch != reference->epoch.str()) {
            complete(key, error("STALE_SESSION_EPOCH"));
            return;
        }

        const bool liveRead = readRequest && !readsLog && !readRequest->expandToken;
        if (liveRead) {
            const auto generation = entry->session->core()->cacheGeneration();
            if (pending->snapshotDeadline == 0) {
                pending->snapshotDeadline = std::min<qint64>(pending->deadline,
                    clock.elapsed() + Budget::SnapshotReadinessBudget.count());
                pending->snapshotGeneration = generation;
            } else if (generation != pending->snapshotGeneration) {
                complete(key, error("CURSOR_STALE"));
                return;
            }
        }
        if (pending->get<WaitTextRequest>() || pending->get<TerminalTaskRequest>()) {
            if (!admit(pending))
                return;
            const QPointer<Service> guard(q);
            auto done = [this, guard, key](QJsonObject payload) {
                if (guard)
                    complete(key, std::move(payload));
            };
            if (pending->get<WaitTextRequest>()) {
                textWaits->call(connection.client, key, *pending->get<WaitTextRequest>(),
                                std::move(done));
            } else {
                terminalTasks->call(connection.client, key, *pending->get<TerminalTaskRequest>(),
                                    std::move(done), *pending->invocation, pending->receiptInputToken);
            }
            return;
        }
        if (pending->get<ClearRequest>()) {
            if (!admit(pending))
                return;
            const QPointer<Service> guard(q);
            clears->call(connection.client, key, *pending->get<ClearRequest>(),
                         [this, guard, key](QJsonObject payload) {
                if (guard)
                    complete(key, std::move(payload));
            });
            return;
        }

        if (shouldUseObservation(pending->terminalRequest(), connection.client)) {
            if (!pending->lease && !admit(pending))
                return;
            const QPointer<Service> guard(q);
            const auto request = pending->terminalRequest();
            terminal->call(connection.client, key, request,
                [this, guard, key, liveRead](QJsonObject value) {
                    if (!guard)
                        return;
                    if (liveRead)
                        completeObservationRead(key, std::move(value));
                    else
                        complete(key, std::move(value));
                }, connection.key, *pending->invocation, InputReplayPolicy::Allow, {},
                pending->receiptInputToken);
            return;
        }
        if (std::holds_alternative<ReadContextRequest>(pending->terminalRequest()))
            readContext(pending, *entry);
        else
            search(pending, *entry);
    }

    void listSessions(PendingRequest* pending)
    {
        const auto key = requestKey(pending->connection, pending->id);
        const auto connection = connections.value(pending->connection);
        const auto request = std::get<ListSessionsRequest>(pending->terminalRequest());
        const ReadUseCaseAdapter reads{{&access, &sessions, &observation, instance},
            capabilityDispatcher, *pending->invocation};
        const auto result = reads.listSessions(connection.key, request);
        if (isError(result)) {
            complete(key, ToolCodec::encodeFailure(*errorIfAny(result)));
            return;
        }
        auto data = std::get<QJsonObject>(result);
        auto rows = data.value("sessions").toArray();
        for (qsizetype i = 0; i < rows.size(); ++i) {
            auto row = rows[i].toObject();
            auto availability = row.value("availability").toObject();
            const bool connected = row.value("connected").toBool();
            if (connected) {
                availability.insert("terminalTasks",
                    terminalTasks->capabilities(connection.client, row.value("sessionId").toString()));
            }
            availability.insert("textWait", connected);
            row.insert("availability", availability);
            rows[i] = row;
        }
        data.insert("sessions", rows);
        complete(key, success(data));
    }

    void readContext(PendingRequest* pending, const SessionDirectory::Entry& entry)
    {
        const auto key = requestKey(pending->connection, pending->id);
        const auto connection = connections.value(pending->connection);
        const auto request = std::get<ReadContextRequest>(pending->terminalRequest());
        if (request.source == ContextSource::Log) {
            if (!admit(pending))
                return;
            const auto result = readLogContext(
                access, sessions, instance, connection.client, logCursorKey, request);
            if (isError(result)) {
                complete(key, ToolCodec::encodeFailure(*errorIfAny(result)));
                return;
            }
            complete(key, success(std::get<QJsonObject>(result)));
            return;
        }
        const ReadUseCaseAdapter reads{{&access, &sessions, &observation, instance},
            capabilityDispatcher, *pending->invocation};
        const auto result = reads.readContext(entry, pending->connection, connection.key, request);
        if (isError(result)) {
            completeObservationRead(key, ToolCodec::encodeFailure(*errorIfAny(result)));
            return;
        }
        complete(key, success(std::get<QJsonObject>(result)));
    }

    bool captureAvailableForSearch(const CaptureRecord& record,
                                   const QString& connectionId,
                                   const QString& clientId,
                                   const SessionDirectory::Entry& entry) const
    {
        if (!entry.session || record.session != entry.id || record.epoch != entry.epoch
            || record.cacheGeneration != entry.session->core()->cacheGeneration()) {
            return false;
        }
        if (record.scope == CaptureScope::Connection) {
            return record.owner == connectionId;
        }
        return record.scope == CaptureScope::Client
            && terminal
            && access.canRead(clientId, entry)
            && terminal->isClientCaptureAvailable(record, clientId, entry);
    }

    void deliverSearchResult(const QString& key, const QString& connectionId,
                             const QString& clientId, const CaptureId& capture,
                             const CaptureRecord& recordCopy, const CaptureSearchResult& found)
    {
        auto* active = findRequest(key);
        if (!active || !active->lease)
            return;
        if (const auto reason = active->lease->check()) {
            complete(key, ToolCodec::encodeFailure(capabilityError(*reason)));
            return;
        }
        const auto current = sessions.find(recordCopy.session);
        const auto live = observation.captures().find(capture.str());
        if (!current || !live
            || !captureAvailableForSearch(*live, connectionId, clientId, *current)) {
            complete(key, error("CAPTURE_NOT_AVAILABLE"));
            return;
        }
        if (live->scope == CaptureScope::Client
            && (live->owner != active->lease->context().principal.value()
                || live->grantVersion != active->lease->context().accessVersion)) {
            complete(key, error("CAPTURE_NOT_AVAILABLE"));
            return;
        }
        if (found.interrupted) {
            complete(key, ToolCodec::encodeFailure(Error{ErrorCode::DeadlineExceeded}));
            return;
        }
        complete(key, success(encodeSearchContextPayload(capture, recordCopy, found)));
    }

    void search(PendingRequest* pending, const SessionDirectory::Entry& entry)
    {
        const auto key = requestKey(pending->connection, pending->id);
        const QString connectionId = pending->connection;
        const QString clientId = connections.value(connectionId).client;
        const auto typed = std::get<SearchContextRequest>(pending->terminalRequest());
        const auto captured = observation.captures().find(typed.capture.str());
        if (!captured || !captureAvailableForSearch(*captured, connectionId, clientId, entry)) {
            complete(key, error("CAPTURE_NOT_AVAILABLE"));
            return;
        }
        if (!admit(pending))
            return;
        const auto* binding = std::get_if<Capabilities::SessionBinding>(&pending->lease->context().resource);
        if (!binding || binding->session.value() != typed.session.str()
            || binding->epoch.value() != typed.epoch.str()) {
            complete(key, ToolCodec::encodeFailure(capabilityError(Capabilities::Rejection::ResourceMismatch)));
            return;
        }
        if (typed.query.isEmpty() || typed.query.toUtf8().size() > 1024
            || typed.maxMatches < 1 || typed.maxMatches > 100) {
            complete(key, ToolCodec::encodeFailure(Error{ErrorCode::InvalidArgument}));
            return;
        }
        const auto& record = *captured;
        if (record.scope == CaptureScope::Client
            && (record.owner != pending->lease->context().principal.value()
                || record.grantVersion != pending->lease->context().accessVersion)) {
            complete(key, error("CAPTURE_NOT_AVAILABLE"));
            return;
        }
        if (!workers) {
            workers = std::make_unique<QThreadPool>();
            workers->setMaxThreadCount(1);
            workers->setExpiryTimeout(1000);
            searchMailbox = std::make_shared<SearchMailbox>(q, this);
        }
        const auto mailbox = searchMailbox;
        const auto cancelled = pending->cancelled;
        const auto recordCopy = record;
        workers->start(QRunnable::create([mailbox, cancelled, key, connectionId, clientId, recordCopy, typed]() mutable {
            NovaTerm::setCurrentThreadName("nvterm-mcp-srch");
            QElapsedTimer timer;
            timer.start();
            const auto found = searchCapture(recordCopy, typed.query, typed.caseSensitive,
                searchScopeName(typed.scope), typed.maxMatches,
                [cancelled, &timer] { return *cancelled || timer.elapsed() > 100; });
            if (*cancelled)
                return;
            const std::lock_guard<std::mutex> lock(mailbox->mutex);
            if (!mailbox->receiver || !mailbox->impl)
                return;
            auto* impl = mailbox->impl;
            QMetaObject::invokeMethod(mailbox->receiver,
                [impl, cancelled, key, connectionId, clientId, capture = typed.capture, recordCopy, found]() {
                    if (!*cancelled)
                        impl->deliverSearchResult(key, connectionId, clientId, capture, recordCopy, found);
                }, Qt::QueuedConnection);
        }));
    }

    Service* q;
    QString stateDirectory;
    QString instanceDirectory;
    QString instance;
    QString address;
    QString loopbackAddress;
    QString listenAddress{QStringLiteral("127.0.0.1")};
    QString status{"Disabled"};
    AccessStore access;
    SessionDirectory sessions;
    std::unique_ptr<FileTransfers> fileTransfers;
    std::unique_ptr<SerialFileTransfers> serialFileTransfers;
    std::unique_ptr<UploadConfirmations> uploadConfirmations;
    HistoryCapabilityAdapter history;
    Capabilities::CapabilityRegistry capabilityRegistry{Capabilities::CapabilityRegistry::implementedCapabilities()};
    Capabilities::CapabilityAuthorization capabilityAuthorization{
        [this](const Capabilities::PrincipalId& principal, Capabilities::EntryKind kind,
               const Capabilities::ResourceBinding& binding, const Capabilities::Definition& definition)
            -> std::optional<Capabilities::AuthorizationSnapshot> {
            if (kind != Capabilities::EntryKind::Mcp || !access.enabled() || !access.version(principal.value()))
                return std::nullopt;
            if (definition.policy == Capabilities::Policy::HistoryRead) return history.snapshot(principal.value(), binding);
            if (const auto* target = std::get_if<Capabilities::SessionBinding>(&binding)) {
                const auto entry = sessions.find(target->session.value());
                if (!entry || !access.canRead(principal.value(), *entry)) return std::nullopt;
                if (definition.policy == Capabilities::Policy::ClearTerminal
                    && !access.canClearTerminal(principal.value(), *entry)) return std::nullopt;
                const auto current = capabilityBinding(access.grantSnapshot(ClientId{principal.value()}, *entry).binding);
                return Capabilities::AuthorizationSnapshot{current, access.version(principal.value())};
            }
            if (!std::holds_alternative<Capabilities::DirectoryBinding>(binding)) return std::nullopt;
            return Capabilities::AuthorizationSnapshot{binding, access.version(principal.value())};
        }};
    Capabilities::CapabilityDispatcher capabilityDispatcher{capabilityRegistry, capabilityAuthorization};
    HttpMcpEndpoint io;
    quint16 listenPort{0};
    QElapsedTimer clock;
    ObservationService observation{[this] { return qint64(clock.elapsed()); }};
    const QByteArray logCursorKey{randomBytes()};
    std::unique_ptr<TerminalInteraction> terminal;
    std::unique_ptr<TerminalClearAdapter> clears;
    std::unique_ptr<TerminalTextWait> textWaits;
    std::unique_ptr<TerminalTasks> terminalTasks;
    std::unique_ptr<QThreadPool> workers;
    std::shared_ptr<SearchMailbox> searchMailbox;
    QTimer timer;
    bool started{false};
    bool listening{false};
    bool scheduled{false};
    bool checkingSessionState{false};
    bool initializingDefaults{false};
    QHash<QString, Connection> connections;
    RequestScheduler scheduler;
    std::map<QString, std::unique_ptr<PendingRequest>> requests;
    quint64 requestCount{0}, rejectedCount{0}, completedCount{0}, cancelledCount{0};
    qsizetype peakRequests{0};
    qint64 maximumRequestMs{0};
};

Service::Service(QString stateDir, QString runtimeDir, std::unique_ptr<CredentialStore> credentials, QObject* parent, quint16 port,
                 QString listenAddress, std::shared_ptr<Resources::ResourceSharingService> resources)
    : QObject(parent), _impl(std::make_unique<Impl>(this, std::move(stateDir), std::move(runtimeDir), std::move(credentials), port, std::move(listenAddress), std::move(resources))) {}
Service::~Service() { stop(); }
AccessStore& Service::access() { return _impl->access; }
SessionDirectory& Service::directory() { return _impl->sessions; }
void Service::setFileUploadStarter(FileTransfers::Start start) { _impl->fileTransfers->setStarter(std::move(start)); }
bool Service::clearUploadMemory() { return _impl->uploadConfirmations->clear(); }
HistoryCapabilityAdapter& Service::history() { return _impl->history; }
std::shared_ptr<Resources::ResourceSharingService> Service::resources() const { return _impl->history.resources(); }
void Service::setHistorySource(Recording::HistoryService* source) { _impl->history.setSource(source); }
QString Service::instanceId() const { return _impl->instance; }
QString Service::endpoint() const { return _impl->address; }
QString Service::httpEndpoint() const { return _impl->listening ? _impl->address : QString{}; }
QStringList Service::httpEndpoints() const
{
    QStringList result;
    if (_impl->loopbackAddress.isEmpty()) return result;
    result.append(_impl->loopbackAddress);
    if (!_impl->address.isEmpty() && _impl->address != _impl->loopbackAddress)
        result.append(_impl->address);
    return result;
}
QString Service::listenAddress() const { return _impl->listenAddress; }
QStringList Service::availableLanAddresses()
{
    QStringList result;
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const auto& interface : interfaces) {
        const auto flags = interface.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning)
            || (flags & QNetworkInterface::IsLoopBack))
            continue;
        for (const auto& entry : interface.addressEntries()) {
            const auto address = entry.ip();
            if (address.protocol() != QAbstractSocket::IPv4Protocol || address.isLoopback()
                || address.isLinkLocal())
                continue;
            const auto text = address.toString();
            if (!result.contains(text)) result.append(text);
        }
    }
    result.sort();
    return result;
}
bool Service::setListenAddress(const QString& address)
{
    auto normalized = address.trimmed();
    if (normalized.isEmpty()
        || normalized.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0)
        normalized = QStringLiteral("127.0.0.1");
    const QHostAddress candidate(normalized);
    if (candidate.isNull()) return false;
    if (candidate.isLoopback()) normalized = QStringLiteral("127.0.0.1");
    if (!candidate.isLoopback() && !availableLanAddresses().contains(candidate.toString()))
        return false;
    if (normalized == _impl->listenAddress) return true;
    _impl->listenAddress = normalized;
    if (_impl->started) {
        // 地址切换会重建监听 socket；现有 MCP 连接随旧 socket 一起断开。
        _impl->io.stop();
        _impl->listening = false;
        _impl->address.clear();
        _impl->loopbackAddress.clear();
        _impl->status = QStringLiteral("Starting");
        _impl->io.start(_impl->listenPort, normalized == QStringLiteral("127.0.0.1")
            ? QString{} : normalized);
    }
    emit changed();
    return true;
}
QString Service::status() const { return _impl->status; }
void Service::stop() { _impl->stop(); }
QJsonObject Service::clientConfiguration() const
{
    const auto token = _impl->access.exportToken();
    if (!token) return {};
    if (httpEndpoint().isEmpty()) return {};
    return {{"mcpServers", QJsonObject{{"novaterm", QJsonObject{
        {"type", "http"}, {"url", httpEndpoint()},
        {"headers", QJsonObject{{"Authorization", "Bearer " + QString::fromLatin1(*token)}}}
    }}}}};
}
QJsonObject Service::ccSwitchConfiguration() const
{
    const auto configuration = clientConfiguration();
    return configuration.value(QStringLiteral("mcpServers")).toObject()
        .value(QStringLiteral("novaterm")).toObject();
}
QJsonObject Service::statistics() const
{
    const auto& captureDurations = _impl->observation.captureDurations();
    std::vector<qint64> durations(captureDurations.begin(), captureDurations.end());
    std::sort(durations.begin(), durations.end());
    const double p95 = durations.empty() ? 0.0 : double(durations[(durations.size() * 95 + 99) / 100 - 1]) / 1000000.0;
    const auto& snapshotAges = _impl->observation.snapshotAges();
    std::vector<qint64> ages(snapshotAges.begin(), snapshotAges.end());
    std::sort(ages.begin(), ages.end());
    const qint64 ageP95 = ages.empty() ? 0 : ages[(ages.size() * 95 + 99) / 100 - 1];
    return {{"requests", QString::number(_impl->requestCount)}, {"rejected", QString::number(_impl->rejectedCount)},
        {"completed", QString::number(_impl->completedCount)}, {"cancelled", QString::number(_impl->cancelledCount)},
        {"reusedCaptures", QString::number(_impl->observation.reusedCaptureCount())},
        {"peakRequests", int(_impl->peakRequests)},
        {"coreCaptureCount", QString::number(_impl->observation.coreCaptureCount())},
        {"snapshotPublishCount", QString::number(_impl->observation.snapshotPublishCount())},
        {"snapshotReuseCount", QString::number(_impl->observation.snapshotReuseCount())},
        {"coalescedReadCount", QString::number(_impl->observation.coalescedReadCount())},
        {"projectionCopiedBytes", QString::number(_impl->observation.projectionCopiedBytes())},
        {"snapshotAgeP95Ms", QString::number(ageP95)},
        {"activeClients", int(_impl->connections.size())}, {"captures", int(_impl->observation.captures().size())},
        {"http", _impl->io.statistics()},
        {"captureP95Ms", p95}, {"maximumRequestMs", _impl->maximumRequestMs}};
}

}
