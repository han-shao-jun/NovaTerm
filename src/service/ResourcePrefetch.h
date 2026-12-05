/**
 * @file   ResourcePrefetch.h
 * @brief  绑定 SSH 连接的详情分批预取与增量缓存。
 */
#pragma once

#include "ResourcePrefetchSchedule.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <limits>

class SshTransport;

namespace NovaTerm::LinuxResource {

/**
 * @brief 仅持有连接和数据；不依赖面板/对话框，切换标签不重启静态采集。
 *
 * 实例作为 SshTransport 的直接子 QObject 挂载，随传输对象一并销毁；
 * 回连时按 connectionGeneration() 换代重置，不跨连接复用旧详情。
 */
class ResourcePrefetch final : public QObject
{
    Q_OBJECT

public:
    /** @brief 获取或创建绑定到该传输的预取实例，并按当前连接代际同步状态。 */
    [[nodiscard]] static ResourcePrefetch* forTransport(SshTransport* transport);

    [[nodiscard]] const QByteArray& data() const noexcept { return _data; }
    [[nodiscard]] bool complete() const noexcept { return _schedule.complete(); }
    [[nodiscard]] bool started() const noexcept { return _started; }

    /** @brief 首帧基础指标完成后启动，避免静态详情阻塞面板首次显示。 */
    void start();

signals:
    /** @brief 本批结果已在本地缓存；后续批次仍按延后/错峰节奏推进。 */
    void updated(bool success);

private:
    explicit ResourcePrefetch(SshTransport* transport);

    void synchronize();
    void armTimer();
    void requestNext();

    SshTransport* _transport;
    QTimer _timer;
    QElapsedTimer _clock;
    PrefetchSchedule _schedule;
    quint64 _generation{std::numeric_limits<quint64>::max()};
    quint64 _requestId{0};
    QByteArray _data;
    bool _started{false};
};

} // namespace NovaTerm::LinuxResource
