// SshTransport 失败路径控制台回归检查。
//
// 不依赖真实 SSH 服务器，验证最容易出错的部分：
//   • 无效配置 → connectToHost() 同步失败并给出 errorString；
//   • 连接被拒（127.0.0.1:1）→ 异步 errorOccurred 且线程正常回收、不崩溃。
//   • 主动断开已连接链路 → 清理后仅通知一次，旧输入/EOF 不影响下一代连接。
//
// 运行：build/bin/novaterm_ssh_transport_check.exe
#include "transport/SshWorkerWakeup.h"
#include "core/ThreadNaming.h"
#include "transport/SshTransport.h"
#include <libssh/libssh.h>
#include <thread>
#include <chrono>
#include "transport/SshCommandCompletion.h"
#include "transport/SshMonitorProtocol.h"
#include "service/LinuxResourceData.h"
#include "service/ResourcePrefetchSchedule.h"

#include <QCoreApplication>
#include <QTimer>
#include <QEvent>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QFile>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <ctime>

#include <cstdio>

class SshTransportTestAccess
{
public:
    static QString eventLoopError(int code, const QString& detail)
    { return SshTransport::eventLoopError(code, detail); }
    static bool waitForWorkerExit(const SshTransport& transport)
    {
        QElapsedTimer cleanup;
        cleanup.start();
        while (transport._workerActive && cleanup.elapsed() < 3000) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return !transport._workerActive;
    }
    static void markConnected(SshTransport& transport)
    { transport._state->connected.store(true); }
    static void knownHosts(SshTransport& transport, const QString& path)
    { transport._state->knownHostsPath = path; }
    static void isolateConfig(SshTransport& transport, const QString& path)
    {
        knownHosts(transport, path);
        transport._state->processUserConfiguration = false;
    }
    static std::weak_ptr<SshTransport::WorkerState> stateRef(const SshTransport& transport)
    { return transport._state; }
    static quint64 generation(const SshTransport& transport)
    { return transport.connectionGeneration(); }
    // 与 worker 相同，经代际校验入队；默认使用当前代际。
    static void append(SshTransport& transport, const QByteArray& bytes)
    { transport._state->emitReadyReadForGeneration(bytes, generation(transport)); }
    static void appendForGeneration(SshTransport& transport, const QByteArray& bytes,
                                    quint64 generation)
    { transport._state->emitReadyReadForGeneration(bytes, generation); }
    static void closeForGeneration(SshTransport& transport, quint64 generation)
    { transport._state->closeInboundForGeneration(generation); }
    static void setPendingWrite(SshTransport& transport, qint64 bytes)
    { transport._state->pendingWriteBytes.store(bytes, std::memory_order_release); }
    static qint64 pendingWrite(const SshTransport& transport)
    { return transport._state->pendingWriteBytes.load(std::memory_order_acquire); }
    static void stopWrites(SshTransport& transport, quint64 generation)
    { transport._state->stopWritesForGeneration(generation); }
    static void releaseWritten(SshTransport& transport, qint64 bytes, quint64 generation)
    { transport._state->releaseWrittenBytesForGeneration(bytes, generation); }
    static qsizetype capacity(const SshTransport& transport)
    { return transport._state->inboundCapacity(); }
    static void close(SshTransport& transport)
    {
        QMutexLocker lock(&transport._state->inboundMutex);
        transport._state->connected.store(true);
        transport._state->inboundClosed = true;
        transport._state->scheduleInboundLocked();
    }
    static bool verifyAsyncDisconnectAndPostDestructionSafety()
    {
        struct Gate {
            QMutex mutex;
            QWaitCondition condition;
            bool started{false};
            bool allowPhase1{false};
            bool phase1Done{false};
            bool allowPhase2{false};
            bool finished{false};
        };
        auto gate = std::make_shared<Gate>();
        std::weak_ptr<SshTransport::WorkerState> weakState;

        int connectedCount = 0;
        int errorCount = 0;
        int warningCount = 0;
        int readyReadCount = 0;
        int bytesWrittenCount = 0;
        int commandFinishedCount = 0;
        int resourceFinishedCount = 0;

        {
            SshConfig cfg;
            cfg.host = QStringLiteral("127.0.0.1");
            cfg.port = 22;
            cfg.username = QStringLiteral("abandoned");
            cfg.password = QStringLiteral("test");
            SshTransport transport(cfg);

            QObject::connect(&transport, &SshTransport::connected, [&] { ++connectedCount; });
            QObject::connect(&transport, &SshTransport::errorOccurred,
                             [&](const QString&) { ++errorCount; });
            QObject::connect(&transport, &SshTransport::warningOccurred,
                             [&](const QString&) { ++warningCount; });
            QObject::connect(&transport, &SshTransport::readyRead,
                             [&](const QByteArray&) { ++readyReadCount; });
            QObject::connect(&transport, &SshTransport::bytesWritten,
                             [&](qint64) { ++bytesWrittenCount; });
            QObject::connect(&transport, &SshTransport::commandFinished,
                             [&](quint64, const QByteArray&, const QByteArray&, const QString&) {
                                 ++commandFinishedCount;
                             });
            QObject::connect(&transport, &SshTransport::resourceSampleFinished,
                             [&](quint64, const QByteArray&, const QString&) {
                                 ++resourceFinishedCount;
                             });

            const quint64 workerGen = transport.connectionGeneration();
            transport._state->running.store(true, std::memory_order_release);
            weakState = transport._state;

            std::shared_ptr<SshTransport::WorkerState> workerState = transport._state;
            transport.startWorkerThread(QThread::create([workerState, workerGen, gate]() {
                NovaTerm::setCurrentThreadName(QThread::currentThread()->objectName().toLatin1().constData());
                {
                    QMutexLocker lock(&gate->mutex);
                    gate->started = true;
                    gate->condition.wakeAll();
                    while (!gate->allowPhase1)
                        gate->condition.wait(&gate->mutex);
                }
                // 阶段 1：transport 已断开，但对象仍存活；
                // 旧代际的所有投递必须被静默抑制，不得污染状态或触发信号。
                workerState->reportError(QStringLiteral("stale error"),
                                         TransportErrorCategory::Io, false, workerGen);
                workerState->emitSignal(&SshTransport::connected, workerGen);
                workerState->emitWarning(QStringLiteral("stale warning"), workerGen);
                workerState->emitReadyReadForGeneration(QByteArrayLiteral("stale bytes"), workerGen);
                workerState->emitBytesWritten(16, workerGen);
                workerState->emitCommandFinished(1, QByteArrayLiteral("out"), {}, {}, workerGen);
                workerState->emitResourceSampleFinished(2, QByteArrayLiteral("sample"), {}, workerGen);
                {
                    QMutexLocker lock(&gate->mutex);
                    gate->phase1Done = true;
                    gate->condition.wakeAll();
                    while (!gate->allowPhase2)
                        gate->condition.wait(&gate->mutex);
                }
                // 阶段 2：SshTransport 已析构；访问配置与投递方法不得 UAF。
                const bool hostMatches = (workerState->config.host == QStringLiteral("127.0.0.1"));
                workerState->reportError(hostMatches ? QStringLiteral("post-dtor") : QStringLiteral("bad"),
                                         TransportErrorCategory::Io, false, workerGen);
                workerState->emitWarning(QStringLiteral("post-dtor warning"), workerGen);
                workerState->emitBytesWritten(8, workerGen);
                {
                    QMutexLocker lock(&gate->mutex);
                    gate->finished = true;
                    gate->condition.wakeAll();
                }
            }));

            {
                QMutexLocker lock(&gate->mutex);
                while (!gate->started)
                    gate->condition.wait(&gate->mutex);
            }

            transport.disconnect();

            // 释放阶段 1，核实旧代回调全部被抑制。
            {
                QMutexLocker lock(&gate->mutex);
                gate->allowPhase1 = true;
                gate->condition.wakeAll();
                while (!gate->phase1Done)
                    gate->condition.wait(&gate->mutex);
            }
            QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
            if (connectedCount != 0 || errorCount != 0 || warningCount != 0
                || readyReadCount != 0 || bytesWrittenCount != 0
                || commandFinishedCount != 0 || resourceFinishedCount != 0
                || transport.isConnected() || !transport.errorString().isEmpty()) {
                return false;
            }

            // 旧线程仍在运行，析构应安全取消这次排队的重连。
            if (!transport.connectToHost() || !transport._restartRequested)
                return false;
        }

        // SshTransport 已析构，但工作线程仍在运行：WorkerState 必须仍存活，
        // 直到工作线程真正退出后才释放（对应 ssh_finalize 延后）。
        if (weakState.expired())
            return false;

        {
            QMutexLocker lock(&gate->mutex);
            gate->allowPhase2 = true;
            gate->condition.wakeAll();
            while (!gate->finished)
                gate->condition.wait(&gate->mutex);
        }

        // 驱动事件循环以回收 QThread，释放其捕获的 WorkerState。
        QElapsedTimer cleanupTimer;
        cleanupTimer.start();
        while (!weakState.expired() && cleanupTimer.elapsed() < 3000) {
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QThread::msleep(5);
        }
        return weakState.expired();
    }

    static bool verifyReportErrorReentrantDestruction()
    {
        auto transport = std::make_unique<SshTransport>(SshConfig{});
        int transportErrors = 0;
        int errorOccurredCount = 0;
        QObject::connect(transport.get(), &SshTransport::transportError,
                         [&](const TransportError&) {
                             ++transportErrors;
                             transport.reset();
                         });
        QObject::connect(transport.get(), &SshTransport::errorOccurred,
                         [&](const QString&) { ++errorOccurredCount; });

        const quint64 gen = transport->connectionGeneration();
        transport->_state->reportError(QStringLiteral("boom"),
                                       TransportErrorCategory::Io, false, gen);
        QCoreApplication::sendPostedEvents(transport.get(), QEvent::MetaCall);
        return transport == nullptr && transportErrors == 1 && errorOccurredCount == 0;
    }
};

// 显式参数才运行隔离本机 SSH；不使用用户密钥，也不写用户 known_hosts。
int localSshCheck(QCoreApplication& app)
{
    QTemporaryDir directory;
    if (!directory.isValid()) return 2;
    for (const QString& name : {QStringLiteral("host"), QStringLiteral("client")}) {
        if (QProcess::execute(QStringLiteral("ssh-keygen"),
                {QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("ed25519"),
                 QStringLiteral("-N"), QString{}, QStringLiteral("-f"),
                 directory.filePath(name)}) != 0)
            return 2;
    }
    QFile config(directory.filePath(QStringLiteral("sshd_config")));
    if (!config.open(QIODevice::WriteOnly)) return 2;
    config.write((QStringLiteral("ListenAddress 127.0.0.1\nPort 42222\nHostKey ")
        + directory.filePath(QStringLiteral("host"))
        + QStringLiteral("\nAuthorizedKeysFile ") + directory.filePath(QStringLiteral("client.pub"))
        + QStringLiteral("\nPidFile ") + directory.filePath(QStringLiteral("pid"))
        + QStringLiteral("\nStrictModes no\nPasswordAuthentication no\nKbdInteractiveAuthentication no\nUsePAM no\nLogLevel ERROR\n")).toUtf8());
    config.close();
    QProcess server;
    server.start(QStringLiteral("/usr/sbin/sshd"),
                 {QStringLiteral("-D"), QStringLiteral("-e"), QStringLiteral("-f"), config.fileName()});
    if (!server.waitForStarted() || server.waitForFinished(200)) {
        std::fprintf(stderr, "[local-ssh] unavailable: %s\n", server.readAllStandardError().constData());
        return 2;
    }
    SshConfig settings;
    settings.host = QStringLiteral("127.0.0.1");
    settings.port = 42222;
    settings.username = QString::fromLocal8Bit(qgetenv("USER"));
    settings.authMethod = QStringLiteral("publickey");
    settings.privateKeyPath = directory.filePath(QStringLiteral("client"));
    SshTransport transport(settings);
    SshTransportTestAccess::knownHosts(transport, directory.filePath(QStringLiteral("known_hosts")));
    QObject::connect(&transport, &SshTransport::hostKeyRequired, &transport,
                     [&] { transport.acceptHostKey(); });
    bool error = false;
    QObject::connect(&transport, &SshTransport::errorOccurred, [&](const QString& message) {
        std::fprintf(stderr, "[local-ssh] %s\n", message.toUtf8().constData());
        error = true;
    });
    const auto waitUntil = [&](const auto& predicate, int timeout) {
        QElapsedTimer timer;
        timer.start();
        while (!predicate() && !error && timer.elapsed() < timeout) {
            app.processEvents();
            QThread::msleep(1);
        }
        return predicate() && !error;
    };
    int result = 0;
    if (!transport.connectToHost() || !waitUntil([&] { return transport.isConnected(); }, 15000)) {
        result = 1;
    } else {
        const auto cpuStart = std::clock();
        QElapsedTimer idle;
        idle.start();
        // 阻塞 Qt 事件循环而非主动轮询，用进程 CPU 时间测 idle。
        QEventLoop idleLoop;
        QTimer::singleShot(2000, &idleLoop, &QEventLoop::quit);
        idleLoop.exec();
        std::printf("[local-ssh] idle CPU=%.3f%% over %lld ms\n",
            100.0 * double(std::clock() - cpuStart) / CLOCKS_PER_SEC
                / (double(idle.elapsed()) / 1000.0), static_cast<long long>(idle.elapsed()));
        QByteArray tail;
        QByteArray framedInput;
        qint64 expectedPayload = 0;
        qint64 checkedPayload = 0;
        bool payloadStarted = false;
        bool payloadInvalid = false;
        qint64 received = 0;
        QObject::connect(&transport, &SshTransport::readyRead, [&](const QByteArray& bytes) {
            received += bytes.size();
            tail.append(bytes);
            if (tail.size() > 1024) tail = tail.right(1024);
            if (expectedPayload > 0 && checkedPayload < expectedPayload) {
                framedInput.append(bytes);
                if (!payloadStarted) {
                    const QByteArray marker("\r\nBEGIN_LOCAL\r\n");
                    const auto offset = framedInput.indexOf(marker);
                    if (offset < 0) {
                        framedInput = framedInput.right(marker.size());
                        return;
                    }
                    framedInput.remove(0, offset + marker.size());
                    payloadStarted = true;
                }
                const auto count = std::min<qint64>(framedInput.size(), expectedPayload - checkedPayload);
                for (qint64 index = 0; index < count; ++index)
                    payloadInvalid |= framedInput[qsizetype(index)] != 'x';
                checkedPayload += count;
                framedInput.clear();
            }
        });
        transport.write("stty -echo; printf '\\nREADY_LOCAL\\n'\n");
        if (!waitUntil([&] { return tail.contains("\r\nREADY_LOCAL\r\n"); }, 3000)) result = 1;
        for (int mib : {10, 50, 100}) {
            tail.clear();
            received = 0;
            expectedPayload = qint64(mib) * 1024 * 1024;
            checkedPayload = 0;
            payloadStarted = false;
            payloadInvalid = false;
            framedInput.clear();
            QElapsedTimer timer;
            timer.start();
            transport.write("printf '\\nBEGIN_LOCAL\\n'; head -c " + QByteArray::number(mib * 1024 * 1024)
                + " /dev/zero | tr '\\000' x; printf '\\nDONE_LOCAL\\n'\n");
            if (!waitUntil([&] { return tail.contains("DONE_LOCAL"); }, 60000)
                || checkedPayload != expectedPayload || payloadInvalid) result = 1;
            std::printf("[local-ssh] %d MiB: %lld bytes / %lld ms\n", mib,
                static_cast<long long>(received), static_cast<long long>(timer.elapsed()));
        }
        expectedPayload = 0;
        tail.clear();
        transport.write("yes x\n");
        if (!waitUntil([&] { return received > 0 && tail.contains("x"); }, 3000)) result = 1;
        bool commandDone = false;
        bool monitorDone = false;
        QObject::connect(&transport, &SshTransport::commandFinished,
            [&](quint64 id, const QByteArray& output, const QByteArray&, const QString& errorText) {
                if (id == 101) {
                    commandDone = errorText.isEmpty() && output == "auxiliary-ok";
                    if (!commandDone) result = 1;
                }
            });
        QObject::connect(&transport, &SshTransport::resourceSampleFinished,
            [&](quint64 id, const QByteArray& output, const QString& errorText) {
                if (id == 102) {
                    NovaTerm::LinuxResource::Sample sample;
                    monitorDone = errorText.isEmpty()
                        && NovaTerm::LinuxResource::parseMetrics(output, sample);
                    if (!monitorDone) result = 1;
                }
            });
        transport.resizeTerminal(91, 31);
        transport.startResourceMonitoring();
        if (!transport.executeCommand(101, QByteArrayLiteral("printf auxiliary-ok"))
            || !transport.requestResourceSample(102)
            || !waitUntil([&] { return commandDone && monitorDone; }, 7000)) result = 1;
        transport.stopResourceMonitoring();
        std::printf("[local-ssh] flood auxiliary-command=%d monitor=%d\n",
                    int(commandDone), int(monitorDone));
        QElapsedTimer interrupt;
        interrupt.start();
        transport.write(QByteArray(1, '\x03'));
        transport.write("printf '\\nINTERRUPTED_LOCAL\\n'\n");
        if (!waitUntil([&] { return tail.contains("INTERRUPTED_LOCAL"); }, 3000)) result = 1;
        std::printf("[local-ssh] Ctrl+C completion=%lld ms\n", static_cast<long long>(interrupt.elapsed()));
        tail.clear();
        transport.write("stty size; printf '\\nSIZE_LOCAL\\n'\n");
        if (!waitUntil([&] { return tail.contains("SIZE_LOCAL"); }, 3000)
            || !tail.contains("31 91")) result = 1;
        std::printf("[local-ssh] resize verified=%d\n", int(tail.contains("31 91")));
        // 独立的 32 目标 Ninja 构建，检查真实 CR 进度输出及 Shell 完成标记。
        QFile source(directory.filePath(QStringLiteral("fixture.cpp")));
        QFile ninja(directory.filePath(QStringLiteral("build.ninja")));
        if (!source.open(QIODevice::WriteOnly) || !ninja.open(QIODevice::WriteOnly)) {
            result = 1;
        } else {
            source.write("int fixture(int value) { return value * value + 1; }\n");
            source.close();
            ninja.write("rule compile\n  command = c++ -c $in -o $out\n");
            for (int index = 0; index < 32; ++index)
                ninja.write("build output" + QByteArray::number(index) + ".o: compile fixture.cpp\n");
            ninja.close();
            tail.clear();
            transport.write("ninja -C '" + directory.path().toUtf8()
                + "' -j 2 && printf '\\nNINJA_LOCAL_OK\\n'\n");
            const bool built = waitUntil([&] { return tail.contains("NINJA_LOCAL_OK"); }, 15000);
            if (!built) result = 1;
            std::printf("[local-ssh] isolated Ninja build=%d\n", int(built));
        }
    }
    transport.disconnect();
    server.terminate();
    if (!server.waitForFinished(3000)) { server.kill(); server.waitForFinished(); }
    return result;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--local-ssh-check")))
        return localSshCheck(app);
    int failures = 0;

    // 只有致命的套接字错误才应附带详情，避免误报之前的通道错误。
    {
        const QString socketDetail = QStringLiteral("Socket error: connection reset by peer");
        const QString generic = QStringLiteral("SSH event loop failed.");
        const auto check = [&](int code, const QString& detail, const QString& expected) {
            const QString actual = SshTransportTestAccess::eventLoopError(code, detail);
            if (actual != expected) {
                std::fprintf(stderr, "[event-loop-error] code=%d detail=%s expected=%s actual=%s\n",
                             code, qPrintable(detail), qPrintable(expected), qPrintable(actual));
                ++failures;
            }
        };
        check(SSH_FATAL, socketDetail,
              QStringLiteral("SSH event loop failed: Socket error: connection reset by peer"));
        check(SSH_REQUEST_DENIED, socketDetail, generic);
        check(SSH_FATAL, QStringLiteral("Channel request failed"), generic);
        check(SSH_NO_ERROR, QString(), generic);
    }

    // 本地端口接受 TCP 连接但不发送 SSH 标识，稳定停在真实的握手等待中。
    {
        QTemporaryDir directory;
        QTcpServer silentPeer;
        if (!directory.isValid() || !silentPeer.listen(QHostAddress::LocalHost))
            return 1;
        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = silentPeer.serverPort();
        cfg.username = QStringLiteral("test");
        cfg.password = QStringLiteral("test");
        auto transport = std::make_unique<SshTransport>(cfg);
        SshTransportTestAccess::isolateConfig(*transport, directory.filePath("known_hosts"));
        const auto weakState = SshTransportTestAccess::stateRef(*transport);
        int errors = 0;
        QObject::connect(transport.get(), &SshTransport::errorOccurred,
                         [&](const QString&) { ++errors; });
        if (!transport->connectToHost() || !silentPeer.waitForNewConnection(3000))
            return 1;
        auto* firstConnection = silentPeer.nextPendingConnection();
        QElapsedTimer elapsed;
        elapsed.start();
        transport->disconnect();
        std::printf("[cancel-pending-ssh] disconnect took %lld ms\n",
                    static_cast<long long>(elapsed.elapsed()));
        if (elapsed.elapsed() >= 500)
            ++failures;

        // 旧握手尚未返回时重连，等旧端口关闭后应启动一次新连接。
        if (!transport->connectToHost())
            return 1;
        QEventLoop retry;
        QObject::connect(&silentPeer, &QTcpServer::newConnection, &retry, &QEventLoop::quit);
        QTimer::singleShot(3000, &retry, &QEventLoop::quit);
        firstConnection->abort();
        retry.exec();
        if (!silentPeer.hasPendingConnections() || errors != 0)
            return 1;
        auto* secondConnection = silentPeer.nextPendingConnection();
        elapsed.restart();
        transport.reset();
        std::printf("[cancel-pending-ssh] destruction took %lld ms\n",
                    static_cast<long long>(elapsed.elapsed()));
        if (elapsed.elapsed() >= 500)
            ++failures;
        secondConnection->abort();
        silentPeer.close();
        elapsed.restart();
        while (!weakState.expired() && elapsed.elapsed() < 3000) {
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QThread::msleep(5);
        }
        if (!weakState.expired())
            ++failures;
    }

    // 详情保留原延后与错峰节奏，不影响独立的基础采样。
    {
        using NovaTerm::LinuxResource::PrefetchSchedule;
        PrefetchSchedule schedule;
        if (schedule.ready(0) || schedule.ready(1199) || !schedule.ready(1200))
            ++failures;
        for (int batch = 0; batch < 3; ++batch) {
            const int start = 1200 + batch * 1000;
            if (schedule.batch() != batch || !schedule.ready(start))
                ++failures;
            schedule.started(start);
            if (schedule.ready(start + 10))
                ++failures;
            schedule.finished(start + 40);
            if (!schedule.complete() && schedule.ready(start + 999))
                ++failures;
        }
        if (!schedule.complete() || schedule.ready(10000))
            ++failures;
        PrefetchSchedule delayed;
        delayed.started(1200);
        delayed.finished(5000);
        if (delayed.ready(5249) || !delayed.ready(5250))
            ++failures;
        PrefetchSchedule failed;
        failed.started(1200);
        failed.finished(1240, false);
        if (failed.ready(2239) || !failed.ready(2240))
            ++failures;
        std::printf("[resource-prefetch] deferred startup/spaced batches/slow completion checked\n");
    }

    // 分批次序本身就是体验约束：概览（os/kernel/host/arch/connection，含 IP）
    // 必须最先，最重的 lspci 排最后；cpuinfo 单独一批（超大主机上输出超限时
    // 不会连带丢掉概览）；每批都要以 @@done 收尾，预取才认这一批有效。
    {
        using namespace NovaTerm::LinuxResource;
        using NovaTerm::LinuxResource::PrefetchSchedule;
        const QByteArray overview = staticCommand(0);
        const QByteArray last = staticCommand(PrefetchSchedule::BatchCount - 1);
        if (!overview.contains("@@os") || !overview.contains("@@connection")
            || !overview.contains("@@ip") || overview.contains("@@cpuinfo")
            || overview.contains("lspci") || overview.contains("@@gpu")
            || !last.contains("lspci") || !last.contains("@@gpu")
            || !staticCommand(1).contains("@@cpuinfo")
            || !staticCommand(PrefetchSchedule::BatchCount).isEmpty())
            ++failures;
        for (int batch = 0; batch < PrefetchSchedule::BatchCount; ++batch) {
            if (!staticCommand(batch).contains("@@done"))
                ++failures;
        }
        std::printf("[resource-prefetch] batch order overview-first/lspci-last/done-marker checked\n");
    }

    // 显式 disconnect 不发布 disconnected，也必须使辅助数据缓存的代际失效。
    {
        SshTransport transport(SshConfig{});
        const auto generation = transport.connectionGeneration();
        transport.disconnect();
        if (transport.connectionGeneration() == generation)
            ++failures;
    }

    // guest 已包含在 user/nice 中；按区间而非开机累计值计算分类占用。
    {
        using namespace NovaTerm::LinuxResource;
        CpuTicks ticks{};
        if (!cpuTicks("cpu 120 12 36 450 8 4 6 4 90 8\ncpu0 1 2 3 4\n", ticks)
            || ticks != CpuTicks{{120, 12, 36, 450, 8, 4, 6, 4}})
            ++failures;
        const CpuTicks previous{100, 10, 30, 400, 5, 2, 3, 0};
        if (cpuUsage(ticks, previous)
            != "CPUUSE\t22.2\t6.7\t2.2\t55.6\t3.3\t10.0\n")
            ++failures;
        if (!cpuUsage(previous, ticks).isEmpty()
            || !cpuUsage(ticks, ticks).isEmpty()
            || cpuTicks("cpu 1 bad 2 3", ticks))
            ++failures;
        std::printf("[linux-resource] CPU delta/guest/reset checked\n");

        // MemAvailable=0 是有效值；仅缺字段才回退，网卡冒号与额外空白可解析。
        const QByteArray raw = "@@stat\ncpu 100 10 30 400 5 2 3 0 80 5\n"
            "@@meminfo\nMemTotal: 1000 kB\nMemFree: 100 kB\n"
            "Buffers: 20 kB\nCached: 200 kB\nSReclaimable: 30 kB\n"
            "SwapTotal: 80 kB\nSwapFree: 20 kB\n"
            " eth0: 1234 0 0 0 0 0 0 0 5678 0 0 0 0 0 0 0\n"
            " lo: 99 0 0 0 0 0 0 0 99 0 0 0 0 0 0 0\n"
            "@@loadavg\n0.12 0.34 0.56 1/10 99\n@@uptime\n123.45 80.00\n";
        Sample sample;
        if (!parseMetrics(raw, sample) || sample.cpuTotal != 550
            || sample.cpuIdle != 405 || sample.memoryAvailableKiB != 350
            || sample.cacheKiB != 250 || sample.swapFreeKiB != 20
            || sample.networks.size() != 1 || sample.networks[0].receivedBytes != 1234
            || sample.networks[0].sentBytes != 5678 || sample.load != "0.12 0.34 0.56")
            ++failures;
        QByteArray zeroAvailable = raw;
        zeroAvailable.replace("MemTotal:", "MemAvailable: 0 kB\nMemTotal:");
        if (!parseMetrics(zeroAvailable, sample) || sample.memoryAvailableKiB != 0
            || parseMetrics("@@stat\ncpu 1 2 3 4\n", sample))
            ++failures;
        parseMetrics(raw, sample);
        const QByteArray fixed = "@@os\nPRETTY_NAME=\"Test Linux\"\n@@cpuinfo\n"
            "processor : 0\nmodel name : Test CPU\nprocessor : 1\n"
            "@@kernel\n6.8\n@@connection\n1.2.3.4 123 10.0.0.1 22\n";
        const QByteArray slow = "@@frequency\n1200000\n@@filesystems\n"
            "Filesystem 1024-blocks Used Available Capacity Mounted on\n"
            "/dev/root 1000 300 700 30% /a b\n";
        const auto detail = information(fixed, slow, sample, {});
        if (!detail.contains("CPU\tTest CPU\t2\t1200.0\t")
            || !detail.contains("MEM\t1000\t650\t350\t65.0\t250\n")
            || !detail.contains("FS\t/dev/root\t1000\t30%\t700\t/a b\n")
            || !detail.contains("Test Linux\t6.8\t\t10.0.0.1\t"))
            ++failures;
        std::printf("[linux-resource] memory/network/static/frequency/filesystem checked\n");
    }

    // GUI 交付暂停/恢复、EOF 排序、世代失效及大流量完整性。
    for (int mib : {10, 50, 100}) {
        SshTransport transport(SshConfig{});
        qint64 received = 0;
        int deliveries = 0;
        bool ended = false;
        QObject::connect(&transport, &SshTransport::readyRead,
            [&](const QByteArray& bytes) {
                for (char byte : bytes) {
                    if (byte != static_cast<char>((received / 4096) % 127))
                        ++failures;
                    ++received;
                }
                ++deliveries;
            });
        QObject::connect(&transport, &SshTransport::disconnected, [&] {
            ended = true;
            if (received != qint64(mib) * 1024 * 1024)
                ++failures;
        });
        transport.setReadPaused(true);
        SshTransportTestAccess::append(transport, QByteArray(4096, 0));
        QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
        if (received != 0)
            ++failures;
        transport.setReadPaused(false);
        QElapsedTimer timer;
        timer.start();
        for (qint64 sent = 4096; sent < qint64(mib) * 1024 * 1024; sent += 4096) {
            while (SshTransportTestAccess::capacity(transport) < 4096)
                QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
            SshTransportTestAccess::append(transport,
                QByteArray(4096, static_cast<char>((sent / 4096) % 127)));
        }
        SshTransportTestAccess::close(transport);
        while (!ended)
            QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
        if (deliveries >= mib * 1024 / 4)
            ++failures;
        std::printf("[inbound] %d MiB complete, deliveries=%d, elapsed=%lld ms\n",
                    mib, deliveries, static_cast<long long>(timer.elapsed()));
        SshTransportTestAccess::append(transport, QByteArrayLiteral("stale"));
        transport.disconnect();
        QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
        if (received != qint64(mib) * 1024 * 1024)
            ++failures;
    }

    // 主动断开必须通知 Session，否则标签一直停在隐藏连接动作的状态。
    for (const bool pendingEof : {false, true}) {
        SshTransport transport(SshConfig{});
        int disconnects = 0;
        int deliveries = 0;
        QObject::connect(&transport, &SshTransport::disconnected, [&] {
            ++disconnects;
            if (transport.isConnected()
                || transport.inboundStatistics().pendingBytes != 0) {
                ++failures;
            }
        });
        QObject::connect(&transport, &SshTransport::readyRead,
                         [&](const QByteArray&) { ++deliveries; });
        transport.disconnect();
        if (disconnects != 0)
            ++failures;

        SshTransportTestAccess::markConnected(transport);
        SshTransportTestAccess::append(transport, QByteArrayLiteral("stale"));
        if (pendingEof)
            SshTransportTestAccess::close(transport);
        transport.disconnect();
        if (disconnects != 1 || transport.isConnected()) {
            std::printf("FAIL: manual SSH disconnect notifications=%d eof=%d\n",
                        disconnects, int(pendingEof));
            ++failures;
        }
        transport.disconnect();
        if (disconnects != 1)
            ++failures;

        // 模拟下一代已连接；处理旧投递不得再次断开或泄漏旧字节。
        SshTransportTestAccess::markConnected(transport);
        QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
        if (!transport.isConnected() || disconnects != 1 || deliveries != 0)
            ++failures;
        transport.disconnect();
        if (disconnects != 2)
            ++failures;
    }

    // 上一代 worker 在断开后才收尾：其入站字节、EOF 与写完成扣减都必须被
    // 代际校验丢弃，不得泄漏到下一代连接、提前断开它或扣减它的写额度。
    {
        SshTransport transport(SshConfig{});
        int disconnects = 0;
        int deliveries = 0;
        QObject::connect(&transport, &SshTransport::disconnected, [&] { ++disconnects; });
        QObject::connect(&transport, &SshTransport::readyRead,
                         [&](const QByteArray&) { ++deliveries; });

        SshTransportTestAccess::markConnected(transport);
        const quint64 stale = SshTransportTestAccess::generation(transport);
        transport.disconnect();
        const quint64 current = SshTransportTestAccess::generation(transport);
        SshTransportTestAccess::markConnected(transport);
        SshTransportTestAccess::setPendingWrite(transport, 100);

        SshTransportTestAccess::appendForGeneration(transport, QByteArrayLiteral("stale"), stale);
        SshTransportTestAccess::closeForGeneration(transport, stale);
        SshTransportTestAccess::releaseWritten(transport, 10, stale);
        SshTransportTestAccess::stopWrites(transport, stale);
        QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
        if (current == stale || disconnects != 1 || deliveries != 0
            || !transport.isConnected()
            || transport.inboundStatistics().pendingBytes != 0
            || SshTransportTestAccess::pendingWrite(transport) != 100) {
            std::printf("FAIL: stale SSH worker generation leaked "
                        "(disconnects=%d deliveries=%d pendingWrite=%lld)\n",
                        disconnects, deliveries,
                        static_cast<long long>(SshTransportTestAccess::pendingWrite(transport)));
            ++failures;
        }

        // 当前代际的同一操作必须生效，证明上面的丢弃来自代际校验。
        SshTransportTestAccess::releaseWritten(transport, 10, current);
        SshTransportTestAccess::appendForGeneration(transport, QByteArrayLiteral("live"), current);
        SshTransportTestAccess::closeForGeneration(transport, current);
        for (int i = 0; i < 100 && disconnects < 2; ++i)
            QCoreApplication::sendPostedEvents(&transport, QEvent::MetaCall);
        if (SshTransportTestAccess::pendingWrite(transport) != 90
            || deliveries != 1 || disconnects != 2) {
            std::printf("FAIL: current SSH worker generation ignored "
                        "(disconnects=%d deliveries=%d pendingWrite=%lld)\n",
                        disconnects, deliveries,
                        static_cast<long long>(SshTransportTestAccess::pendingWrite(transport)));
            ++failures;
        } else {
            std::printf("[stale-worker-generation] ok\n");
        }
    }

    // 控制通知可先于等待到达，多次通知只保留一个可读标记。
    {
        SshWorkerWakeup wakeup;
        ssh_event event = ssh_event_new();
        int callbacks = 0;
        struct Context { SshWorkerWakeup* wakeup; int* callbacks; } context{&wakeup, &callbacks};
        if (!wakeup.valid() || !event
            || ssh_event_add_fd(event, wakeup.descriptor(), POLLIN,
                [](socket_t, int, void* data) {
                    auto& value = *static_cast<Context*>(data);
                    value.wakeup->consume();
                    ++*value.callbacks;
                    return 0;
                }, &context) != SSH_OK) {
            ++failures;
        } else {
            for (int i = 0; i < 10000; ++i)
                wakeup.notify();
            ssh_event_dopoll(event, 1000);
            if (callbacks != 1)
                ++failures;
            ssh_event_dopoll(event, 30);
            if (callbacks != 1)
                ++failures;
            std::thread producer([&wakeup] {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                wakeup.notify();
            });
            ssh_event_dopoll(event, 1000);
            producer.join();
            if (callbacks != 2)
                ++failures;
            ssh_event_remove_fd(event, wakeup.descriptor());
        }
        if (event)
            ssh_event_free(event);
        std::printf("[worker-wakeup] early/coalesced/blocked notification checked\n");
    }

    // ── 单次命令完成顺序：EOF 不等于 exit-status ───────────
    {
        SshCommandCompletion completion;
        completion.observeOutputEnd();
        if (completion.result() != SshCommandCompletion::Result::Pending)
            ++failures;
        completion.observeExitStatus(0);
        if (completion.result() != SshCommandCompletion::Result::Exited
            || completion.exitStatus().value_or(-1) != 0) {
            ++failures;
        }

        completion.reset();
        completion.observeExitStatus(7);
        if (completion.result() != SshCommandCompletion::Result::Pending)
            ++failures;
        completion.observeOutputEnd();
        if (completion.result() != SshCommandCompletion::Result::Exited
            || completion.exitStatus().value_or(-1) != 7) {
            ++failures;
        }

        completion.reset();
        completion.observeOutputEnd();
        completion.observeRemoteClose();
        if (completion.result()
            != SshCommandCompletion::Result::MissingExitStatus) {
            ++failures;
        }
        std::printf("[command-completion] EOF/status ordering checked\n");
    }

    // 可选磁盘段超过条目/字节预算时保留核心指标，下一帧仍按严格预算解析。
    for (int padding : {0, 1800}) {
        SshMonitorFrameParser parser;
        QByteArray frame = "__NOVATERM_METRICS_BEGIN__\t90\n"
            "@@stat\ncpu 100 0 50 200 0 0 0 0\n"
            "@@meminfo\nMemTotal: 1000 kB\nMemAvailable: 500 kB\n"
            "@@filesystems\nFilesystem 1024-blocks Used Available Capacity Mounted on\n";
        const int rows = padding == 0 ? 600 : 100;
        for (int row = 0; row < rows; ++row)
            frame += "/dev/root 1000 500 500 50% /" + QByteArray(padding, 'x') + '\n';
        frame += "__NOVATERM_METRICS_END__\t90\n";
        const auto result = parser.append(frame);
        NovaTerm::LinuxResource::Sample sample;
        if (result.error != SshMonitorFrameParser::Error::None || result.frames.size() != 1) {
            ++failures;
            continue;
        }
        const auto& payload = result.frames[0].payload;
        if (!NovaTerm::LinuxResource::parseMetrics(payload, sample)
            || sample.memoryTotalKiB != 1000 || payload.size() > SshMonitorFrameParser::MaxFrameBytes
            || NovaTerm::LinuxResource::fileSystems(payload).size() > 128)
            ++failures;
        QByteArray next = "__NOVATERM_METRICS_BEGIN__\t91\n";
        for (int row = 0; row <= SshMonitorFrameParser::MaxFrameEntries; ++row)
            next += "required\n";
        if (parser.append(next).error != SshMonitorFrameParser::Error::EntryLimit)
            ++failures;
    }

    // ── 协议解析：分片、合帧、错误帧和上限 ──────────────────
    {
        SshMonitorFrameParser parser;
        auto result = parser.append(
            QByteArrayLiteral("__NOVATERM_METRICS_BEG"));
        if (!result.frames.isEmpty()
            || result.error != SshMonitorFrameParser::Error::None)
            ++failures;
        result = parser.append(QByteArrayLiteral(
            "IN__\t7\nCPU\t100\t20\nMEM\t1000\t600\t0\t0\n"
            "__NOVATERM_METRICS_END__\t7\n"
            "__NOVATERM_METRICS_BEGIN__\t8\nNET\teth0\t10\t20\n"
            "__NOVATERM_METRICS_END__\t8\n"));
        if (result.error != SshMonitorFrameParser::Error::None
            || result.frames.size() != 2
            || result.frames[0].requestId != 7
            || !result.frames[0].payload.contains("MEM\t1000")
            || result.frames[1].requestId != 8) {
            ++failures;
        }

        result = parser.append(QByteArrayLiteral(
            "__NOVATERM_METRICS_BEGIN__\t9\nCPU\t1\t1\n"
            "__NOVATERM_METRICS_END__\t10\n"));
        if (result.error == SshMonitorFrameParser::Error::None)
            ++failures;

        QByteArray tooMany("__NOVATERM_METRICS_BEGIN__\t11\n");
        for (int i = 0; i <= SshMonitorFrameParser::MaxFrameEntries; ++i)
            tooMany.append("NET\teth0\t1\t2\n");
        result = parser.append(tooMany);
        if (result.error == SshMonitorFrameParser::Error::None)
            ++failures;

        QByteArray oversizedFrame("__NOVATERM_METRICS_BEGIN__\t12\n");
        for (int i = 0; i < 10; ++i)
            oversizedFrame.append(QByteArray(14 * 1024, 'x') + '\n');
        result = parser.append(oversizedFrame);
        if (result.error == SshMonitorFrameParser::Error::None)
            ++failures;

        result = parser.append(QByteArray(
            SshMonitorFrameParser::MaxBufferedBytes + 1, 'x'));
        if (result.error == SshMonitorFrameParser::Error::None)
            ++failures;
        std::printf("[monitor-protocol] fragmentation/multiple/invalid/limits checked\n");
    }

    // ── 用例 1：无效配置 → 同步失败 ─────────────────────────
    {
        SshConfig cfg;   // host / username 均为空
        SshTransport transport(cfg);
        // 未连接时不得接受资源监控等辅助命令，避免请求滞留到下一代连接。
        if (transport.executeCommand(1, QByteArrayLiteral("true")))
            ++failures;
        transport.startResourceMonitoring();
        if (transport.requestResourceSample(2))
            ++failures;
        const bool ok = transport.connectToHost();
        std::printf("[invalid-config] connectToHost=%d error='%s'\n",
                    static_cast<int>(ok),
                    transport.errorString().toUtf8().constData());
        if (ok)
            ++failures;
    }

    // ── 用例 2：连接被拒 → 异步 errorOccurred + 线程回收 ─────
    {
        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;          // 无服务监听 → 立即 connection refused
        cfg.username = QStringLiteral("test");
        cfg.password = QStringLiteral("test");

        SshTransport transport(cfg);
        QObject::connect(&transport, &SshTransport::errorOccurred,
                         [&](const QString& error) {
            std::printf("[refused] errorOccurred='%s'\n",
                        error.toUtf8().constData());
            if (error.isEmpty())
                ++failures;
            QTimer::singleShot(0, &app, &QCoreApplication::quit);
        });
        QObject::connect(&transport, &SshTransport::connected, [&]() {
            std::printf("[refused] UNEXPECTED connected\n");
            ++failures;
            QTimer::singleShot(0, &app, &QCoreApplication::quit);
        });
        QObject::connect(&transport, &SshTransport::disconnected, [&]() {
            std::printf("[refused] UNEXPECTED disconnected\n");
            ++failures;
        });

        const bool ok = transport.connectToHost();
        std::printf("[refused] connectToHost=%d\n", static_cast<int>(ok));
        if (!ok) {
            ++failures;
            return 1;
        }

        transport.write("pending-before-failure");
        QTimer::singleShot(15000, &app, [&]() {
            std::printf("[refused] TIMEOUT: no error within 15s\n");
            ++failures;
            app.quit();
        });
        app.exec();

        // 建连失败后 transport 仍保留供重连使用，但已退出的线程不应再接收写入。
        if (!SshTransportTestAccess::waitForWorkerExit(transport))
            return 1;
        transport.write("after-failure");
        if (SshTransportTestAccess::pendingWrite(transport) != 0) {
            std::printf("FAIL: stopped SSH worker retained writes after connection failure\n");
            ++failures;
        }
        std::printf("[refused] teardown ok, errorString='%s'\n",
                    transport.errorString().toUtf8().constData());
    }

    // ── 用例 3：工作线程异步退出、旧代抑制与析构后安全释放 ────
    if (!SshTransportTestAccess::verifyAsyncDisconnectAndPostDestructionSafety()) {
        std::printf("[async-disconnect] FAIL\n");
        ++failures;
    } else {
        std::printf("[async-disconnect] ok\n");
    }

    // ── 用例 4：transportError 槽同步销毁 transport 时不触发后续 UAF ──
    if (!SshTransportTestAccess::verifyReportErrorReentrantDestruction()) {
        std::printf("[reentrant-error-dtor] FAIL\n");
        ++failures;
    } else {
        std::printf("[reentrant-error-dtor] ok\n");
    }

    if (failures == 0)
        std::printf("RESULT: PASS\n");
    else
        std::printf("RESULT: FAIL (%d)\n", failures);
    return failures == 0 ? 0 : 1;
}
