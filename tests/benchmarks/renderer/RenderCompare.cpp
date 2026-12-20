/** @file RenderCompare.cpp
 * 同一进程入口、不同运行实例，对比两种终端视图从提交输入到消费内容版本的延迟。
 * 不包含应用外壳、PTY 与网络，不把渲染回执当作显示器呈现时间。
 */
#include "core/terminal/TerminalCore.h"
#include "renderer/RhiBackend.h"
#include "renderer/TerminalRenderer.h"
#include "ui/terminal/TerminalItem.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QTextStream>
#include <algorithm>
#include <ctime>

static void waitEvents(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

int main(int argc, char** argv)
{
    QQuickWindow::setGraphicsApi(NovaTerm::preferredQuickGraphicsApi());
    QApplication app(argc, argv);
    const auto backend = app.arguments().value(1);
    const bool quick = backend == "qml";
    if (!quick && backend != "widgets")
        return 1;
    TerminalCore core(80, 24);
    const QSize size(1080, 610);
    const QFont font(QStringLiteral("DejaVu Sans Mono"), 12);
    std::unique_ptr<TerminalRenderer> widget;
    std::unique_ptr<QQuickWindow> window;
    std::unique_ptr<TerminalItem> item;
    if (quick) {
        window = std::make_unique<QQuickWindow>();
        window->resize(size);
        item = std::make_unique<TerminalItem>(window->contentItem());
        item->setFont(font);
        item->setSize(size);
        core.resize(item->gridColumns(), item->gridRows());
        item->setCore(&core);
        window->show();
    } else {
        widget = std::make_unique<TerminalRenderer>(&core);
        widget->setFont(font);
        widget->resize(size);
        widget->show();
    }
    waitEvents(400);
    const auto revision = [&] {
        return quick ? item->lastRenderedRevision() : widget->renderProgress().lastRenderedRevision;
    };
    QTextStream out(stdout);
    out << backend << " " << core.columns() << "x" << core.rows() << Qt::endl;
    // 逐次等待目标版本，排除丢帧或合帧造成的虚高成绩。两种路径都在 GUI 线程采样。
    for (int lines : {1, 32, 512}) {
        QVector<double> samples;
        QElapsedTimer total;
        std::clock_t cpu = 0;
        const int count = lines == 512 ? 40 : 100;
        qsizetype bytes = 0;
        for (int i = -10; i < count; ++i) {
            QByteArray batch;
            for (int j = 0; j < lines; ++j)
                batch += "\033[32m[INFO]\033[0m seq=" + QByteArray::number(i * lines + j)
                    + " abcdefghijklmnopqrstuvwxyz 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ\r\n";
            if (i == 0) {
                total.start();
                cpu = std::clock();
            }
            QElapsedTimer timer;
            timer.start();
            if (!core.writeInput(batch).fullyAccepted() || !core.waitForIdle())
                return 2;
            const auto target = core.modelRevision();
            while (revision() < target && timer.elapsed() < 3000)
                waitEvents(1);
            if (revision() < target)
                return 3;
            if (i >= 0) {
                samples.append(timer.nsecsElapsed() / 1e6);
                bytes += batch.size();
            }
        }
        const double seconds = total.nsecsElapsed() / 1e9;
        const double cpuMs = 1000.0 * (std::clock() - cpu) / CLOCKS_PER_SEC / count;
        std::sort(samples.begin(), samples.end());
        out << backend << " lines=" << lines << " batches=" << count
            << " p50_ms=" << samples[count / 2 - 1] << " p95_ms=" << samples[count * 95 / 100 - 1]
            << " cpu_ms_per_batch=" << cpuMs << " MiB_s=" << bytes / 1048576.0 / seconds << Qt::endl;
    }

    // 连续输出允许合帧；背压只推迟未接收的字节，计时包含末帧追平。
    QByteArray stream;
    for (int i = 0; i < 160000; ++i)
        stream += "\033[36m[stream]\033[0m " + QByteArray::number(i) + " " + QByteArray(64, 'x') + "\r\n";
    const auto frames = [&] { return quick ? item->framesRendered() : widget->renderProgress().framesRendered; };
    if (!frames())
        return 6;
    const auto before = frames();
    const auto cpu = std::clock();
    QElapsedTimer timer;
    timer.start();
    qsizetype sent = 0;
    while (sent < stream.size() && timer.elapsed() < 30000) {
        const auto result = core.writeInput(QByteArrayView(stream).sliced(sent).first(
            std::min<qsizetype>(65536, stream.size() - sent)));
        sent += result.acceptedBytes;
        if (result.backpressured || result.acceptedBytes == 0)
            waitEvents(1);
        else
            QCoreApplication::processEvents();
    }
    while (core.queueStatistics().queuedBytes && timer.elapsed() < 30000)
        waitEvents(1);
    if (sent != stream.size() || !core.waitForIdle(1000))
        return 4;
    const auto target = core.modelRevision();
    while (revision() < target && timer.elapsed() < 35000)
        waitEvents(1);
    if (revision() < target)
        return 5;
    const double elapsed = timer.nsecsElapsed() / 1e9;
    out << backend << " stream_bytes=" << sent << " seconds=" << elapsed
        << " MiB_s=" << sent / 1048576.0 / elapsed << " frames=" << frames() - before
        << " cpu_s=" << double(std::clock() - cpu) / CLOCKS_PER_SEC << Qt::endl;
}
