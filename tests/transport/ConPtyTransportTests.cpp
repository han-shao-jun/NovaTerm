#include "platform/windows/conpty/ConPtyApi.h"
#include "platform/windows/conpty/ConPtySession.h"
#include "session/LocalShellProfile.h"
#include "transport/ITransport.h"
#include "transport/LocalShellTransport.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <limits>

namespace {

QString childExecutable()
{
    return QDir(QCoreApplication::applicationDirPath())
        .filePath(QStringLiteral("novaterm_conpty_test_child.exe"));
}

LocalShellConfig childConfig(QStringList arguments)
{
    LocalShellConfig config;
    config.profile.name = QStringLiteral("ConPTY test child");
    config.profile.executable = childExecutable();
    config.profile.arguments = std::move(arguments);
    return config;
}

int currentThreadCount()
{
    NovaTerm::Windows::WinHandle snapshot(
        CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (!snapshot)
        return -1;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    int count = 0;
    SetLastError(ERROR_SUCCESS);
    if (Thread32First(snapshot.get(), &entry)) {
        do {
            if (entry.th32OwnerProcessID == GetCurrentProcessId())
                ++count;
        } while (Thread32Next(snapshot.get(), &entry));
        if (GetLastError() != ERROR_NO_MORE_FILES)
            return -1;
    } else {
        return -1;
    }
    return count;
}

DWORD currentHandleCount()
{
    DWORD count = 0;
    return GetProcessHandleCount(GetCurrentProcess(), &count) ? count : 0;
}

int currentTestChildProcessCount()
{
    NovaTerm::Windows::WinHandle snapshot(
        CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot)
        return -1;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    int count = 0;
    SetLastError(ERROR_SUCCESS);
    if (Process32FirstW(snapshot.get(), &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile,
                         L"novaterm_conpty_test_child.exe") == 0) {
                ++count;
            }
        } while (Process32NextW(snapshot.get(), &entry));
        if (GetLastError() != ERROR_NO_MORE_FILES)
            return -1;
    } else {
        return -1;
    }
    return count;
}

QByteArray collectUntilDisconnected(LocalShellTransport& transport,
                                    int timeoutMs = 10000)
{
    QByteArray output;
    QObject::connect(&transport, &ITransport::readyRead, &transport,
                     [&output](const QByteArray& data) { output.append(data); });
    QSignalSpy disconnected(&transport, &ITransport::disconnected);
    if (!transport.connectToHost())
        return {};
    if (disconnected.isEmpty())
        disconnected.wait(timeoutMs);
    return output;
}

const QString HostExitArgument = QStringLiteral("--exit-after-process-create");

/** @brief 以独立宿主进程启动会话，并在子进程刚创建时终止自身。 */
int runExitingHost()
{
    NovaTerm::Windows::setConPtyFailureStageForTest(
        NovaTerm::Windows::ConPtyFailureStage::HostExitAfterProcessCreate);
    LocalShellTransport transport;
    transport.setSessionConfig(childConfig({QStringLiteral("hold")}));
    return transport.connectToHost() ? QCoreApplication::exec() : 1;
}

} // namespace

class ConPtyTransportTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();
    void profilesAndEnvironmentMerge();
    void windowsArgumentRoundTrip();
    void workingDirectoryAndEnvironmentReachChild();
    void exitReasonsAndIdempotentClose();
    void duplexLoadAndBackpressure();
    void inputDispatchOverloadIsBounded();
    void latestResizeWins();
    void startFailureRollsBackAndCanRestart();
    void injectedStartupStagesRollBack();
    void hostExitDuringStartupLeavesNoChild();
    void repeatedLifecycleReturnsResourcesToBaseline();
    void bundledConPtyIsPreferredAndForwardsTuiModes();
};

void ConPtyTransportTests::initTestCase()
{
    QVERIFY2(QFileInfo::exists(childExecutable()), qPrintable(childExecutable()));
    qRegisterMetaType<TransportExitReason>();
}

void ConPtyTransportTests::profilesAndEnvironmentMerge()
{
    const auto profiles = LocalShellProfiles::defaults(QStringLiteral("C:/missing"));
    QCOMPARE(profiles.size(), 4);
    QCOMPARE(profiles[0].executable, QStringLiteral("cmd.exe"));
    QCOMPARE(profiles[1].executable, QStringLiteral("powershell.exe"));
    QCOMPARE(profiles[2].executable, QStringLiteral("pwsh.exe"));
    QCOMPARE(profiles[3].executable, QStringLiteral("wsl.exe"));
    QVERIFY(profiles[0].environment.value(QStringLiteral("TERM")).isEmpty());
    QCOMPARE(profiles[3].environment.value(QStringLiteral("TERM")),
             QStringLiteral("xterm-256color"));

    const auto distro = LocalShellProfiles::wslDistribution(QStringLiteral("Ubuntu Test"));
    QCOMPARE(distro.arguments,
             QStringList({QStringLiteral("--distribution"), QStringLiteral("Ubuntu Test")}));

    LocalShellConfig config;
    config.profile = profiles[0];
    config.profile.environment.insert(QStringLiteral("NOVATERM_MERGE"),
                                      QStringLiteral("profile"));
    config.environment.insert(QStringLiteral("NOVATERM_MERGE"),
                              QStringLiteral("session"));
    QCOMPARE(config.mergedEnvironment().value(QStringLiteral("NOVATERM_MERGE")),
             QStringLiteral("session"));
    const QByteArray block = NovaTerm::Windows::environmentBlockForTest(
        config.mergedEnvironment());
    QVERIFY(block.size() >= 2 * qsizetype(sizeof(wchar_t)));
    const auto* end = reinterpret_cast<const wchar_t*>(block.constData()
                                                       + block.size());
    QCOMPARE(end[-1], wchar_t(0));
    QCOMPARE(end[-2], wchar_t(0));
}

void ConPtyTransportTests::windowsArgumentRoundTrip()
{
    const QString executable = childExecutable();
    const QStringList arguments = {
        QStringLiteral("argv"), QStringLiteral("with space"), QString(),
        QStringLiteral("embedded\"quote"), QStringLiteral("trailing\\"),
        QStringLiteral("two\\\\\"forms")};
    const QString commandLine = NovaTerm::Windows::buildWindowsCommandLine(
        executable, arguments);
    int argc = 0;
    const std::wstring wide = commandLine.toStdWString();
    LPWSTR* parsed = CommandLineToArgvW(wide.c_str(), &argc);
    QVERIFY(parsed != nullptr);
    QCOMPARE(argc, arguments.size() + 1);
    QCOMPARE(QString::fromWCharArray(parsed[0]), executable);
    for (int index = 0; index < arguments.size(); ++index)
        QCOMPARE(QString::fromWCharArray(parsed[index + 1]), arguments[index]);
    LocalFree(parsed);

    LocalShellTransport transport;
    transport.setSessionConfig(childConfig(arguments));
    const QByteArray output = collectUntilDisconnected(transport);
    for (const QString& argument : arguments.mid(1)) {
        const QByteArray utf8 = argument.toUtf8();
        QVERIFY2(output.contains(QByteArray::number(utf8.size()) + ':' + utf8),
                 output.constData());
    }
}

void ConPtyTransportTests::workingDirectoryAndEnvironmentReachChild()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto config = childConfig({QStringLiteral("probe")});
    config.workingDirectory = directory.path();
    config.profile.environment.insert(QStringLiteral("NOVATERM_CONPTY_PROBE"),
                                      QStringLiteral("profile"));
    config.environment.insert(QStringLiteral("NOVATERM_CONPTY_PROBE"),
                              QStringLiteral("session value"));
    LocalShellTransport transport;
    transport.setSessionConfig(config);
    const QByteArray output = collectUntilDisconnected(transport);
    QVERIFY2(output.contains("ENV=session value"), output.constData());
    QVERIFY2(output.contains(QDir::toNativeSeparators(directory.path()).toUtf8()),
             output.constData());
}

void ConPtyTransportTests::exitReasonsAndIdempotentClose()
{
    {
        LocalShellTransport transport;
        transport.setSessionConfig(childConfig({QStringLiteral("exit"), QStringLiteral("0")}));
        QSignalSpy exited(&transport, &ITransport::exited);
        QSignalSpy disconnected(&transport, &ITransport::disconnected);
        QVERIFY(transport.connectToHost());
        QVERIFY(exited.wait(5000));
        QCOMPARE(exited.size(), 1);
        QCOMPARE(exited.first()[0].toUInt(), 0U);
        QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
                 TransportExitReason::NormalExit);
        if (disconnected.isEmpty())
            QVERIFY(disconnected.wait(1000));
        QCOMPARE(disconnected.size(), 1);
    }
    {
        LocalShellTransport transport;
        transport.setSessionConfig(childConfig({QStringLiteral("exit"), QStringLiteral("7")}));
        QSignalSpy exited(&transport, &ITransport::exited);
        QVERIFY(transport.connectToHost());
        QVERIFY(exited.wait(5000));
        QCOMPARE(exited.first()[0].toUInt(), 7U);
        QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
                 TransportExitReason::FailedExit);
    }
    {
        LocalShellTransport transport;
        transport.setSessionConfig(childConfig({QStringLiteral("crash")}));
        QSignalSpy exited(&transport, &ITransport::exited);
        QVERIFY(transport.connectToHost());
        QVERIFY(exited.wait(5000));
        QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
                 TransportExitReason::Crash);
    }
    {
        LocalShellTransport transport;
        transport.setSessionConfig(childConfig({QStringLiteral("hold")}));
        QSignalSpy connected(&transport, &ITransport::connected);
        QSignalSpy exited(&transport, &ITransport::exited);
        QSignalSpy disconnected(&transport, &ITransport::disconnected);
        bool wrongThread = false;
        connect(&transport, &ITransport::disconnected, this, [&wrongThread] {
            wrongThread = QThread::currentThread() != qApp->thread();
        });
        connect(&transport, &ITransport::exited, this,
                [&wrongThread](quint32, TransportExitReason) {
            wrongThread = wrongThread
                || QThread::currentThread() != qApp->thread();
        });
        connect(&transport, &ITransport::errorOccurred, this,
                [&wrongThread](const QString&) {
            wrongThread = wrongThread
                || QThread::currentThread() != qApp->thread();
        });
        QVERIFY(transport.connectToHost());
        QVERIFY(connected.wait(5000));
        int heartbeats = 0;
        QTimer heartbeat;
        heartbeat.setInterval(1);
        connect(&heartbeat, &QTimer::timeout, this, [&heartbeats] { ++heartbeats; });
        heartbeat.start();
        QElapsedTimer callTime;
        callTime.start();
        transport.disconnect();
        transport.disconnect();
        transport.write(QByteArrayLiteral("after close"));
        transport.resizeTerminal(100, 40);
        QVERIFY2(callTime.elapsed() < 50, "disconnect blocked the GUI thread");
        QVERIFY(disconnected.wait(10000));
        QTRY_VERIFY_WITH_TIMEOUT(heartbeats > 0, 100);
        QCOMPARE(disconnected.size(), 1);
        QCOMPARE(exited.size(), 1);
        QVERIFY(exited.first()[0].toUInt()
                != (std::numeric_limits<quint32>::max)());
        QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
                 TransportExitReason::UserClosed);
        QVERIFY(!wrongThread);
    }
}

void ConPtyTransportTests::duplexLoadAndBackpressure()
{
    // conhost 在 VT 输入模式下逐字符解析输入，子进程每次 ReadFile 只拿到
    // ~256 字节，实测吞吐仅 7~60 KB/s；2 MiB 输入无法在超时内送达，故取 256 KiB。
    constexpr qsizetype InputBytes = 256 * 1024;
    constexpr qsizetype OutputBytes = 6 * 1024 * 1024; // > OutputCapacity(4 MiB)，保证背压被触发
    QByteArray input(InputBytes, 'I');
    std::uint64_t expectedHash = 1469598103934665603ULL;
    for (const char value : input) {
        expectedHash ^= static_cast<unsigned char>(value);
        expectedHash *= 1099511628211ULL;
    }

    LocalShellTransport transport;
    transport.setSessionConfig(childConfig({QStringLiteral("duplex"),
        QString::number(InputBytes), QString::number(OutputBytes)}));
    QSignalSpy connected(&transport, &ITransport::connected);
    QSignalSpy disconnected(&transport, &ITransport::disconnected);
    QByteArray output;
    bool paused = false;
    bool readPauseActive = false;
    bool deliveredWhilePaused = false;
    connect(&transport, &ITransport::readyRead, this,
            [&](const QByteArray& data) {
        output.append(data);
        if (readPauseActive)
            deliveredWhilePaused = true;
        if (!paused && output.size() >= 512 * 1024) {
            paused = true;
            readPauseActive = true;
            transport.setReadPaused(true);
            QTimer::singleShot(150, &transport, [&transport, &readPauseActive] {
                readPauseActive = false;
                transport.setReadPaused(false);
            });
        }
    });
    QVERIFY(transport.connectToHost());
    QVERIFY(connected.wait(5000));
    // 输入队列上限 1 MiB（ConPtySession::InputCapacity），超限写入按 Overload
    // 拒绝。这里分块写入，队列满时等写线程消化后重试，同时验证输入侧背压。
    constexpr qsizetype InputChunk = 256 * 1024;
    QSignalSpy transportErrors(&transport, &ITransport::transportError);
    qsizetype sent = 0;
    int rejected = 0;
    QTimer pump;
    pump.setInterval(5);
    connect(&pump, &QTimer::timeout, this, [&] {
        while (sent < input.size()) {
            const qsizetype errorsBefore = transportErrors.count();
            const QByteArray chunk = input.mid(sent, InputChunk);
            transport.write(chunk);
            if (transportErrors.count() != errorsBefore) {
                ++rejected;
                return;
            }
            sent += chunk.size();
        }
        pump.stop();
    });
    pump.start();
    QVERIFY2(disconnected.wait(60000),
             qPrintable(QStringLiteral("sent=%1 rejected=%2 output=%3 O=%4 paused=%5 tail=%6")
                            .arg(sent)
                            .arg(rejected)
                            .arg(output.size())
                            .arg(output.count('O'))
                            .arg(paused)
                            .arg(QString::fromLatin1(output.right(120).toHex(' ')))));
    QVERIFY(paused);
    QVERIFY(!deliveredWhilePaused);
    QVERIFY2(output.count('O') >= OutputBytes, QByteArray::number(output.size()).constData());
    const QByteArray marker = QByteArray("READ=") + QByteArray::number(InputBytes)
        + ";HASH=" + QByteArray::number(expectedHash);
    QVERIFY2(output.contains(marker), output.right(256).constData());
}

void ConPtyTransportTests::inputDispatchOverloadIsBounded()
{
    LocalShellTransport transport;
    transport.setSessionConfig(childConfig({QStringLiteral("hold")}));
    QSignalSpy connected(&transport, &ITransport::connected);
    QSignalSpy errors(&transport, &ITransport::errorOccurred);
    QSignalSpy disconnected(&transport, &ITransport::disconnected);
    QVERIFY(transport.connectToHost());
    QVERIFY(connected.wait(5000));
    // 超过会话 1 MiB 队列的大粘贴进入传输层积压，不应被拒绝。
    transport.write(QByteArray(5 * 1024 * 1024, 'X'));
    QCOMPARE(errors.size(), 0);
    // 积压总量超过 64 MiB 上限才按 Overload 拒绝。
    transport.write(QByteArray(64 * 1024 * 1024, 'Y'));
    QCOMPARE(errors.size(), 1);
    QVERIFY(errors.first().first().toString().contains(QStringLiteral("capacity")));
    transport.disconnect();
    QVERIFY(disconnected.wait(5000));
}

void ConPtyTransportTests::latestResizeWins()
{
    LocalShellTransport transport;
    transport.setSessionConfig(childConfig({QStringLiteral("size")}));
    QByteArray output;
    connect(&transport, &ITransport::readyRead, this,
            [&output](const QByteArray& data) { output.append(data); });
    QSignalSpy connected(&transport, &ITransport::connected);
    QSignalSpy disconnected(&transport, &ITransport::disconnected);
    QVERIFY(transport.connectToHost());
    QVERIFY(connected.wait(5000));
    for (int index = 0; index < 200; ++index)
        transport.resizeTerminal(80 + index % 30, 24 + index % 10);
    transport.resizeTerminal(123, 47);
    QVERIFY(disconnected.wait(5000));
    QVERIFY2(output.contains("SIZE=123x47"), output.constData());
}

void ConPtyTransportTests::startFailureRollsBackAndCanRestart()
{
    LocalShellTransport transport;
    auto invalid = childConfig({QStringLiteral("exit"), QStringLiteral("0")});
    invalid.profile.executable = QStringLiteral("Z:/missing/NovaTerm-no-such-program.exe");
    transport.setSessionConfig(invalid);
    QSignalSpy exited(&transport, &ITransport::exited);
    QSignalSpy disconnected(&transport, &ITransport::disconnected);
    QVERIFY(transport.connectToHost());
    QVERIFY(disconnected.wait(5000));
    QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
             TransportExitReason::StartFailed);

    transport.setSessionConfig(childConfig({QStringLiteral("exit"), QStringLiteral("0")}));
    exited.clear();
    disconnected.clear();
    QVERIFY(transport.connectToHost());
    QVERIFY(disconnected.wait(5000));
    QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
             TransportExitReason::NormalExit);
}

void ConPtyTransportTests::injectedStartupStagesRollBack()
{
    using NovaTerm::Windows::ConPtyFailureStage;
    const QList<ConPtyFailureStage> stages = {
        ConPtyFailureStage::InputPipe,
        ConPtyFailureStage::OutputPipe,
        ConPtyFailureStage::PseudoConsole,
        ConPtyFailureStage::JobCreate,
        ConPtyFailureStage::JobConfigure,
        ConPtyFailureStage::AttributeProbe,
        ConPtyFailureStage::AttributeInitialize,
        ConPtyFailureStage::AttributeUpdate,
        ConPtyFailureStage::JobAssign,
        ConPtyFailureStage::ProcessCreate,
        ConPtyFailureStage::WorkerThreads,
        ConPtyFailureStage::ReaderThread,
        ConPtyFailureStage::WriterThread,
        ConPtyFailureStage::ProcessWaitThread,
    };
    const DWORD baselineHandles = currentHandleCount();
    const int baselineProcesses = currentTestChildProcessCount();
    QVERIFY(baselineProcesses >= 0);
    for (const ConPtyFailureStage stage : stages) {
        LocalShellTransport transport;
        transport.setSessionConfig(childConfig({QStringLiteral("exit"), QStringLiteral("0")}));
        QSignalSpy exited(&transport, &ITransport::exited);
        QSignalSpy disconnected(&transport, &ITransport::disconnected);
        NovaTerm::Windows::setConPtyFailureStageForTest(stage);
        QVERIFY(transport.connectToHost());
        QVERIFY(disconnected.wait(5000));
        QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
                 TransportExitReason::StartFailed);
        NovaTerm::Windows::setConPtyFailureStageForTest(ConPtyFailureStage::None);

        exited.clear();
        disconnected.clear();
        QVERIFY(transport.connectToHost());
        QVERIFY(disconnected.wait(5000));
        QCOMPARE(qvariant_cast<TransportExitReason>(exited.first()[1]),
                 TransportExitReason::NormalExit);
        QTRY_COMPARE_WITH_TIMEOUT(currentTestChildProcessCount(),
                                  baselineProcesses, 5000);
    }
    NovaTerm::Windows::setConPtyFailureStageForTest(ConPtyFailureStage::None);
    qInfo("Startup rollback handles: baseline=%lu final=%lu",
          baselineHandles, currentHandleCount());
    // 部分 Windows 10 版本在 ConPTY API 内遗留已退出 conhost 的 Process 句柄。
    // 独立复现及关闭顺序对照见 conpty_handle_leak_repro.c；保留严格句柄断言，
    // 不按循环次数扣除平台泄漏，否则可能掩盖本项目新增的泄漏。
    QTRY_VERIFY_WITH_TIMEOUT(currentHandleCount() <= baselineHandles, 5000);
}

void ConPtyTransportTests::hostExitDuringStartupLeavesNoChild()
{
    const int baseline = currentTestChildProcessCount();
    QVERIFY(baseline >= 0);
    QProcess host;
    host.setStandardOutputFile(QProcess::nullDevice());
    host.setStandardErrorFile(QProcess::nullDevice());
    host.start(QCoreApplication::applicationFilePath(), {HostExitArgument});
    QVERIFY2(host.waitForFinished(10000), qPrintable(host.errorString()));
    QCOMPARE(host.exitStatus(), QProcess::NormalExit);
    QCOMPARE(host.exitCode(), 0);
    // 宿主在启动中途退出时，子进程须随 Job 一起结束，不能残留。
    QTRY_COMPARE_WITH_TIMEOUT(currentTestChildProcessCount(), baseline, 5000);
}

void ConPtyTransportTests::repeatedLifecycleReturnsResourcesToBaseline()
{
    {
        LocalShellTransport warmup;
        warmup.setSessionConfig(childConfig({QStringLiteral("exit"), QStringLiteral("0")}));
        QSignalSpy disconnected(&warmup, &ITransport::disconnected);
        QVERIFY(warmup.connectToHost());
        QVERIFY(disconnected.wait(5000));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    const DWORD baselineHandles = currentHandleCount();
    const int baselineThreads = currentThreadCount();
    const int baselineProcesses = currentTestChildProcessCount();
    QVERIFY(baselineHandles > 0);
    QVERIFY(baselineThreads > 0);
    QVERIFY(baselineProcesses >= 0);

    for (int iteration = 0; iteration < 200; ++iteration) {
        LocalShellTransport transport;
        transport.setSessionConfig(childConfig({QStringLiteral("exit"), QStringLiteral("0")}));
        QSignalSpy disconnected(&transport, &ITransport::disconnected);
        QVERIFY2(transport.connectToHost(), qPrintable(transport.errorString()));
        QVERIFY2(disconnected.wait(5000), qPrintable(QString::number(iteration)));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    qInfo("Repeated lifecycle resources: handles=%lu/%lu threads=%d/%d children=%d/%d (final/baseline)",
          currentHandleCount(), baselineHandles, currentThreadCount(), baselineThreads,
          currentTestChildProcessCount(), baselineProcesses);
    // 先核对线程/子进程；句柄断言失败会立即返回，不能再将后续未执行的断言记为通过。
    // 进程内临时线程可以在长循环中退出；减少不是泄漏。查询失败（-1）也不能通过。
    QTRY_VERIFY_WITH_TIMEOUT(currentThreadCount() > 0
                                && currentThreadCount() <= baselineThreads, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(currentTestChildProcessCount(), baselineProcesses, 5000);
    qInfo("Repeated lifecycle thread/child checks passed");
    // 与启动回滚一样，保留严格句柄断言。详见独立复现及 2026-10-19 排查记录。
    QTRY_COMPARE_WITH_TIMEOUT(currentHandleCount(), baselineHandles, 5000);
}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    if (app.arguments().contains(HostExitArgument))
        return runExitingHost();
    ConPtyTransportTests tests;
    return QTest::qExec(&tests, argc, argv);
}

void ConPtyTransportTests::bundledConPtyIsPreferredAndForwardsTuiModes()
{
    using NovaTerm::Windows::ConPtyApi;
    using NovaTerm::Windows::ConPtyBackend;
    const QDir binary(QCoreApplication::applicationDirPath());
    const bool shipped = QFileInfo::exists(binary.filePath(QStringLiteral("conpty.dll")))
        && QFileInfo::exists(binary.filePath(QStringLiteral("OpenConsole.exe")));
    const bool forcedSystem = qEnvironmentVariable("NOVATERM_CONPTY")
        .compare(QStringLiteral("system"), Qt::CaseInsensitive) == 0;
    QVERIFY(ConPtyApi::resolve());
    QCOMPARE(ConPtyApi::backend(),
             shipped && !forcedSystem ? ConPtyBackend::Bundled : ConPtyBackend::System);
    if (ConPtyApi::backend() != ConPtyBackend::Bundled)
        QSKIP("随包 ConPTY 未部署或被 NOVATERM_CONPTY=system 关闭；系统 ConPTY 会吞掉这些模式。");

    LocalShellTransport transport;
    transport.setSessionConfig(childConfig({QStringLiteral("modes")}));
    QByteArray output;
    connect(&transport, &ITransport::readyRead, this,
            [&output](const QByteArray& data) { output.append(data); });
    QSignalSpy disconnected(&transport, &ITransport::disconnected);
    QVERIFY(transport.connectToHost());
    QVERIFY(disconnected.wait(10000));
    QVERIFY2(output.contains("MODES_SENT"), output.constData());
    QVERIFY2(output.contains("\x1b[?1049h"), output.constData());
    QVERIFY2(output.contains("\x1b[?1000h"), output.constData());
    QVERIFY2(output.contains("\x1b[?1006h"), output.constData());
}

#include "ConPtyTransportTests.moc"
