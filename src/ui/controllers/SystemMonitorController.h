/**
 * @file SystemMonitorController.h
 * @brief M4 远端系统资源监视与系统信息 QML 控制器（NTQ-401）。
 *
 * 复用 SshTransport 常驻采集通道、LinuxResourceData 与 ResourcePrefetch，
 * 按 SshTransport* 隔离缓存与采样代际，面板隐藏或窗口最小化时暂停采样。
 */
#pragma once

#include "service/LinuxResourceData.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>
#include <utility>

class SshTransport;

namespace NovaTerm::LinuxResource {
class ResourcePrefetch;
}

namespace NovaTerm::Ui {

class SystemMonitorController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY metricsChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY metricsChanged)
    Q_PROPERTY(QString sessionLabel READ sessionLabel NOTIFY metricsChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY metricsChanged)
    Q_PROPERTY(int cpuPercent READ cpuPercent NOTIFY metricsChanged)
    Q_PROPERTY(QString cpuText READ cpuText NOTIFY metricsChanged)
    Q_PROPERTY(int memoryPercent READ memoryPercent NOTIFY metricsChanged)
    Q_PROPERTY(QString memoryText READ memoryText NOTIFY metricsChanged)
    Q_PROPERTY(QString memoryDetail READ memoryDetail NOTIFY metricsChanged)
    Q_PROPERTY(int swapPercent READ swapPercent NOTIFY metricsChanged)
    Q_PROPERTY(QString swapText READ swapText NOTIFY metricsChanged)
    Q_PROPERTY(QString swapDetail READ swapDetail NOTIFY metricsChanged)
    Q_PROPERTY(QStringList interfaces READ interfaces NOTIFY metricsChanged)
    Q_PROPERTY(QString selectedInterface READ selectedInterface WRITE setSelectedInterface NOTIFY metricsChanged)
    Q_PROPERTY(QString rxRateText READ rxRateText NOTIFY metricsChanged)
    Q_PROPERTY(QString txRateText READ txRateText NOTIFY metricsChanged)
    Q_PROPERTY(QVariantList trafficSamples READ trafficSamples NOTIFY metricsChanged)
    Q_PROPERTY(QVariantMap systemInfo READ systemInfo NOTIFY systemInfoChanged)

public:
    explicit SystemMonitorController(QObject* parent = nullptr);
    ~SystemMonitorController() override;

    void setSessionContext(const QString& sessionLabel, SshTransport* transport);
    Q_INVOKABLE void setPanelVisible(bool visible);
    Q_INVOKABLE void setWindowMinimized(bool minimized);
    Q_INVOKABLE void setSystemInfoVisible(bool visible);

    [[nodiscard]] bool available() const noexcept;
    [[nodiscard]] bool connected() const noexcept;
    [[nodiscard]] QString sessionLabel() const { return _activeLabel; }
    [[nodiscard]] QString statusMessage() const;
    [[nodiscard]] int cpuPercent() const noexcept;
    [[nodiscard]] QString cpuText() const;
    [[nodiscard]] int memoryPercent() const noexcept;
    [[nodiscard]] QString memoryText() const;
    [[nodiscard]] QString memoryDetail() const;
    [[nodiscard]] int swapPercent() const noexcept;
    [[nodiscard]] QString swapText() const;
    [[nodiscard]] QString swapDetail() const;
    [[nodiscard]] QStringList interfaces() const;
    [[nodiscard]] QString selectedInterface() const;
    void setSelectedInterface(const QString& iface);
    [[nodiscard]] QString rxRateText() const;
    [[nodiscard]] QString txRateText() const;
    [[nodiscard]] QVariantList trafficSamples() const;
    [[nodiscard]] QVariantMap systemInfo() const { return _systemInfo; }

    /** @brief 语言切换后刷新依赖 tr() 的状态提示。 */
    void retranslate() { emit metricsChanged(); }

    /** @brief 解析 NovaTerm::LinuxResource::information 输出为 QVariantMap（供单测与 UI 复用）。 */
    [[nodiscard]] static QVariantMap parseSystemInformation(const QByteArray& formattedOutput);
    [[nodiscard]] static QString formatMemoryDetail(quint64 usedKiB, quint64 totalKiB);

signals:
    void metricsChanged();
    void systemInfoChanged();

private:
    struct MonitorContext
    {
        QPointer<SshTransport> transport;
        QPointer<NovaTerm::LinuxResource::ResourcePrefetch> prefetch;
        QString label;
        QString statusMessage;
        quint64 nextRequestId{1};
        /// 最近一次发出的采样请求；暂停、重连或换会话后旧请求的结果不再计入基线。
        quint64 pendingRequestId{0};
        bool samplingStarted{false};
        bool hasBaseline{false};
        NovaTerm::LinuxResource::Sample previousSample{};
        NovaTerm::LinuxResource::Sample latestSample{};
        QByteArray latestPayload;
        QByteArray latestCpuUsageLine;
        QElapsedTimer sampleClock;
        qint64 lastSampleMs{0};

        int cpuPercent{0};
        QString cpuText{QStringLiteral("—")};
        int memoryPercent{0};
        QString memoryText{QStringLiteral("—")};
        QString memoryDetail{QStringLiteral("—")};
        int swapPercent{0};
        QString swapText{QStringLiteral("—")};
        QString swapDetail{QStringLiteral("—")};

        QStringList interfaces;
        QString selectedInterface;
        QHash<QString, QVector<std::pair<double, double>>> trafficByInterface;
        QHash<QString, std::pair<double, double>> latestRates;
    };

    MonitorContext* ensureContext(SshTransport* transport, const QString& label);
    MonitorContext* activeContext() const;
    void removeContext(SshTransport* transport);
    /// 停止远端采样并丢弃基线，恢复后重新建立，避免速率跨暂停期平均。
    void pauseSampling(MonitorContext* ctx);
    void updateSamplingTimer();
    void requestNextSample();
    void handleSample(SshTransport* transport, const QByteArray& payload, const QString& errorMessage);
    void rebuildSystemInfo();

    QHash<SshTransport*, MonitorContext*> _contexts;
    QPointer<SshTransport> _activeTransport;
    QString _activeLabel;
    QTimer _pollTimer;
    bool _panelVisible{true};
    bool _windowMinimized{false};
    bool _systemInfoVisible{false};
    QVariantMap _systemInfo;
};

} // namespace NovaTerm::Ui
