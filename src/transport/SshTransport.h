/**
 * @file   SshTransport.h
 * @brief  SSH 传输：基于 libssh 的 ITransport 实现。
 *
 * libssh 的连接与认证 API 是同步阻塞的，因此本类将整个会话生命周期放在一个
 * 专用工作线程中；认证完成后的 channel I/O 改为非阻塞状态机。GUI 线程通过
 * 共享 WorkerState 内的原子量 / 互斥队列与工作线程交互：
 *   GUI 线程 → 工作线程：connectToHost()/write()/resizeTerminal()/disconnect()
 *   工作线程 → GUI 线程：通过 WorkerState 持有 ownerMutex + QueuedConnection 投递信号
 *
 * 共享状态（含配置快照、互斥队列、唤醒 socket 与 libssh init/finalize 引用）全部
 * 收拢在 std::shared_ptr<WorkerState> 中；即便断开等待超时放弃工作线程，析构本对象
 * 后工作线程也不持有裸 this，不会触发 UAF 或提前 ssh_finalize()。
 *
 * 密码、私钥口令仅存在于 SshConfig 构造快照中，不写入日志或配置文件。
 */
#pragma once

#include "ITransport.h"
#include "session/SessionTypes.h"

#include <QMutex>
#include <QQueue>
#include <QThread>
#include <QWaitCondition>
#include <atomic>
#include <memory>
#include <utility>

class SshWorkerWakeup;

class SshTransport final : public ITransport
{
    Q_OBJECT
public:
    struct InboundStatistics {
        quint64 receivedBytes{0};
        quint64 deliveredBytes{0};
        qsizetype pendingBytes{0};
        qsizetype peakBytes{0};
    };

    /** @brief 有界输入交付统计；在锁内取得一致副本。 */
    [[nodiscard]] InboundStatistics inboundStatistics() const;

    explicit SshTransport(SshConfig config, QObject* parent = nullptr);
    ~SshTransport() override;

    bool connectToHost() override;
    /**
     * @brief 回收当前连接；若原先已连接，清理结束时同步发出一次 disconnected。
     * @note 重复断开不重复通知，旧输入/EOF 投递在返回前失效。
     */
    void disconnect() override;
    void write(const QByteArray& data) override;
    void resizeTerminal(int cols, int rows) override;
    [[nodiscard]] bool isConnected() const override;

    /** @brief 连接代际；显式断开即递增，辅助数据缓存不可跨代复用。 */
    [[nodiscard]] quint64 connectionGeneration() const noexcept
    {
        return _connectionGeneration.load(std::memory_order_acquire);
    }

    [[nodiscard]] QString errorString() const override;
    /** @brief SFTP 等同主机辅助通道使用的只读连接快照。 */
    [[nodiscard]] const SshConfig& sessionConfig() const noexcept;
    /** @brief 当前 SSH 连接用于主机密钥信任的 known_hosts 路径。 */
    [[nodiscard]] const QString& knownHostsPath() const noexcept;

    bool setReadPaused(bool paused) override;
    [[nodiscard]] TransportCapabilities capabilities() const override
    {
        return TransportCapability::PauseReads
            | TransportCapability::ResizeTerminal
            | TransportCapability::KeepAlive
            | TransportCapability::Reconnect;
    }

    // 主机密钥验证决策（GUI 线程调用，唤醒工作线程中被阻塞的等待）。
    void acceptHostKey();
    void rejectHostKey();

    /**
     * @brief 在当前 SSH 连接上异步执行一个非交互命令。
     * @param requestId 调用方生成的请求 ID，完成信号原样返回。
     * @param command   UTF-8 Shell 命令。
     * @return 已加入有界队列时返回 true；未连接、命令无效或已有请求时返回 false。
     */
    [[nodiscard]] bool executeCommand(quint64 requestId, QByteArray command);
    /** @brief 已经验证的服务端主机密钥指纹，仅用于本机目标身份隔离。 */
    [[nodiscard]] QString serverHostKeyFingerprint() const;

    /** @brief 启用请求驱动的常驻资源采集通道；不会立即执行采样。 */
    void startResourceMonitoring();
    /** @brief 停止采集并请求工作线程关闭远端脚本与通道。 */
    void stopResourceMonitoring();
    /**
     * @brief 在常驻通道上请求一帧 CPU、内存和网络计数。
     * @param includeFileSystems 详情可见时在同一帧附加 df 原文。
     * @return 请求已接收时返回 true；未连接、未启用或已有在途请求时返回 false。
     */
    [[nodiscard]] bool requestResourceSample(quint64 requestId,
                                             bool includeFileSystems = false);

signals:
    // 需要 UI 决策：首次信任 / 主机密钥变更。未处理（无连接）时等待方会
    // 因 disconnect 或超时安全中止，不会永久阻塞。
    void hostKeyRequired(const SshHostKeyInfo& info);

    /** @brief 辅助 exec channel 完成；信号始终投递到 GUI 线程。 */
    void commandFinished(quint64 requestId, const QByteArray& standardOutput,
                         const QByteArray& standardError,
                         const QString& errorMessage);
    /**
     * @brief 常驻资源采集通道的一次请求完成；失败时 payload 为空。
     * @note payload 按 @@stat / @@meminfo / @@loadavg / @@uptime 分节，
     *       meminfo 节尾附带 /proc/net/dev 原文；所有计算由消费方在本地完成。
     */
    void resourceSampleFinished(quint64 requestId, const QByteArray& payload,
                                const QString& errorMessage);

private:
    friend class SshTransportTestAccess;

    struct CommandRequest
    {
        // ID 只用于把异步结果匹配回调用方，不参与 SSH 协议。
        quint64 requestId{0};
        QByteArray command;
    };

    /**
     * @brief GUI 线程与工作线程共享的全部会话状态。
     *
     * 工作线程仅持有 std::shared_ptr<WorkerState>，不持有裸 SshTransport*。
     * 析构 SshTransport 时先在 ownerMutex 内置空 owner，使被放弃的僵尸线程
     * 安全结束并自行释放 libssh（ssh_finalize）与所有互斥队列，绝不触发 UAF。
     */
    struct WorkerState
    {
        WorkerState(SshTransport* transport, SshConfig configValue,
                    QString knownHostsValue);
        ~WorkerState();

        // 锁序约束：
        //   1. lifecycleMutex 为叶锁，持锁期间不再获取其他锁；
        //   2. 业务队列锁（inboundMutex/writeMutex/commandMutex/monitorMutex/keyMutex/errorMutex）
        //      内部只可再获取 ownerMutex；
        //   3. ~SshTransport 仅持 ownerMutex 置空 owner，绝不反向拿业务锁。
        mutable QMutex ownerMutex;
        SshTransport* owner{nullptr};

        mutable QMutex lifecycleMutex;
        std::atomic<quint64> activeGeneration{0};

        SshConfig config;
        QString knownHostsPath;
        int keepAliveMs{0};
        bool processUserConfiguration{true}; ///< 隔离测试可关闭环境中的 SSH 配置

        std::atomic<bool> running{false};
        std::atomic<bool> connected{false};
        std::atomic<bool> readPaused{false};

        // 最多一个 queued delivery；暂停时保留字节，关闭/重连使旧投递失效。
        mutable QMutex inboundMutex;
        QByteArray inbound;
        qsizetype inboundHead{0};
        quint64 inboundGeneration{0};
        bool inboundScheduled{false};
        bool inboundClosed{false};
        quint64 inboundReceivedBytes{0};
        quint64 inboundDeliveredBytes{0};
        qsizetype inboundPeakBytes{0};

        // 写队列：GUI 线程 append，工作线程在事件循环里 drain。
        mutable QMutex writeMutex;
        QByteArray writeQueue;
        std::atomic<qint64> pendingWriteBytes{0};

        // 资源监控等低频辅助命令最多保留一个，防止慢服务端积压轮询任务。
        mutable QMutex commandMutex;
        QQueue<CommandRequest> commandQueue;
        std::atomic<bool> commandActive{false};

        // 常驻监控控制面：GUI 线程只写此状态，SSH channel 始终由工作线程拥有。
        mutable QMutex monitorMutex;
        bool monitorEnabled{false};
        quint64 monitorGeneration{0};
        quint64 monitorRequestId{0};
        bool monitorIncludeFileSystems{false};

        // 待处理 PTY 尺寸，单字发布（高 16 位列、低 16 位行，0 表示无请求），
        // 避免两个独立原子导致的 (列, 行) 撕裂读。
        std::atomic<uint32_t> pendingSize{0};

        // 主机密钥决策：-1 未决，0 拒绝，1 接受。
        mutable QMutex keyMutex;
        int keyDecision{-1};
        QString serverHostKeyFingerprint;
        QWaitCondition keyWait;

        mutable QMutex errorMutex;
        QString errorString;

        std::shared_ptr<SshWorkerWakeup> wakeup;

        [[nodiscard]] qsizetype inboundCapacity() const;
        void scheduleInboundLocked();
        void emitReadyReadForGeneration(const QByteArray& data, quint64 generation);
        /// worker 收尾时标记入站 EOF；代际已变则忽略。
        void closeInboundForGeneration(quint64 generation);
        /// 写入完成后扣减待写字节；代际已变则忽略。
        void releaseWrittenBytesForGeneration(qint64 bytes, quint64 generation);
        void reportError(const QString& message,
                         TransportErrorCategory category = TransportErrorCategory::Io,
                         bool retryable = false,
                         quint64 generation = 0);
        void emitSignal(void (SshTransport::*signal)(), quint64 generation);
        void emitWarning(const QString& warning, quint64 generation);
        void emitHostKeyRequired(const SshHostKeyInfo& info, quint64 generation);
        void emitBytesWritten(qint64 bytes, quint64 generation);
        void emitCommandFinished(quint64 requestId, QByteArray standardOutput,
                                 QByteArray standardError, QString errorMessage,
                                 quint64 generation);
        void emitResourceSampleFinished(quint64 requestId, QByteArray payload,
                                        QString errorMessage, quint64 generation);

        template <typename Fn>
        void postToOwner(quint64 generation, Fn&& fn);
    };

    // 命令长度、输出量和执行时间均设上限，避免异常服务端耗尽本地资源。
    static constexpr qint64 MaxPendingWriteBytes = 1024 * 1024;
    static constexpr qsizetype MaxInboundBytes = 1024 * 1024;
    static constexpr qsizetype InboundDeliveryBytes = 64 * 1024;
    static constexpr qsizetype ShellReadBudgetBytes = 256 * 1024;
    static constexpr qsizetype AuxiliaryReadBudgetBytes = 64 * 1024;
    static constexpr int ReadBudgetMs = 2;
    static constexpr qsizetype MaxCommandBytes = 16 * 1024;
    static constexpr qsizetype MaxCommandOutputBytes = 1024 * 1024;
    static constexpr int CommandTimeoutMs = 5000;
    static constexpr int MonitorEstablishTimeoutMs = 5000;
    static constexpr int MonitorResponseTimeoutMs = 5000;
    static constexpr int MonitorMaxBackoffMs = 30000;
    static constexpr qsizetype MaxMonitorStderrBytes = 16 * 1024;
    static constexpr int ConnectTimeoutSec = 10;
    static constexpr int TeardownWaitMs = 15000;
    // 析构路径的等待上限：连接/密钥/认证/channel 每步阻塞调用以
    // ConnectTimeoutSec 为单步上限，串行最坏可超过单次 TeardownWaitMs。
    static constexpr int TeardownDestructorWaitMs = 60000;

    /** @brief 把 (cols, rows) 打包成单字待处理尺寸；任一 <= 0 时返回 0。 */
    [[nodiscard]] static constexpr uint32_t packPendingSize(int cols, int rows)
    {
        if (cols <= 0 || rows <= 0)
            return 0;
        const uint32_t c = cols > 0xFFFF ? 0xFFFFu : uint32_t(cols);
        const uint32_t r = rows > 0xFFFF ? 0xFFFFu : uint32_t(rows);
        return (c << 16) | r;
    }

    /** @brief 拆回 (cols, rows)；0 返回 {0, 0}。 */
    [[nodiscard]] static constexpr std::pair<int, int> unpackPendingSize(uint32_t packed)
    {
        if (packed == 0)
            return {0, 0};
        return {int(packed >> 16), int(packed & 0xFFFFu)};
    }

    class WorkerLoop;
    void deliverInbound(quint64 generation);
    static void workerMain(std::shared_ptr<WorkerState> state, quint64 generation);
    void disconnectInternal(int waitMs);

    std::atomic<quint64> _connectionGeneration{0};
    std::shared_ptr<WorkerState> _state;
    QThread* _thread{nullptr};
    // true 表示上一任工作线程超时未退出并已放弃自毁（不持有裸 this）；
    // 禁止在此实例上再次启动新会话。仅 GUI 线程读写。
    bool _workerAbandoned{false};
};
