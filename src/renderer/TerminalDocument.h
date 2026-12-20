/** @file TerminalDocument.h
 * 两种终端视图共用的逻辑行命中与快照复制。负行号表示相对活动屏首行的历史显示行。
 */
#pragma once
#include "HistoryLayout.h"
#include "TerminalLinkDetector.h"
#include "core/ThreadNaming.h"
#include "core/terminal/TerminalCore.h"
#include <QPromise>
#include <QThreadPool>
#include <stdexcept>

namespace NovaTerm {

inline TerminalLink documentLink(TerminalCore& core, const HistoryLayout& layout,
                                 int layoutColumns, const QPoint& target)
{
    const auto snapshot = core.logicalRowSnapshot(target.y());
    NovaTerm::TerminalLinkDetector detector(target);
    bool includeLive = target.y() >= 0;
    if (target.y() < 0 || snapshot.joinsHistory) {
        const qsizetype count = layout.size();
        const qsizetype index = count + std::min(-1, target.y());
        if (index < 0 || layoutColumns != snapshot.columns)
            return {};
        const auto& display = layout[index];
        const auto line = snapshot.history.lineById(display.lineId);
        if (!line)
            return {};
        const bool joinsLive = snapshot.joinsHistory && !line->hardBreak
            && display.lineId == snapshot.history.lastLineId();
        if (includeLive && !joinsLive)
            return {};
        // 按实际重排切片恢复列号，历史末行可与活动屏首行属于同一逻辑行。
        for (auto i = index - display.wrapIndex; i < count && i >= 0; ++i) {
            const auto& part = layout[i];
            if (part.lineId != display.lineId)
                break;
            if (part.endCell > qsizetype(line->cells.size()))
                return {};
            for (auto j = part.startCell; j < part.endCell; ++j)
                detector.append(line->cells[j], int(i - count), int(j - part.startCell));
        }
        includeLive = joinsLive;
    }
    if (includeLive) {
        int row = snapshot.firstRow;
        int col = 0;
        for (const auto& cell : snapshot.cells) {
            detector.append(cell, row, col);
            if (++col == snapshot.columns) {
                col = 0;
                ++row;
            }
        }
    }
    const auto id = detector.linkId();
    return detector.resolve(id ? core.linkTarget(id) : QString{});
}

// 后台任务只持有快照和不可变布局，不捕获视图或核心指针。
inline QFuture<QPair<QString, QString>> copyDocument(TerminalCore& core, const ScrollbackSnapshot& history,
                                                     const HistoryLayout& layout, Position start, Position end,
                                                     bool background)
{
    auto screen = core.snapshot();
    std::vector<bool> continuation(std::size_t(screen.rows));
    for (int row = std::max(0, start.row); row < screen.rows && row <= end.row; ++row)
        continuation[std::size_t(row)] = core.rowContinuation(row);
    auto promise = std::make_shared<QPromise<QPair<QString, QString>>>();
    promise->start();
    auto future = promise->future();
    auto copy = [promise, history, layout, screen = std::move(screen), continuation = std::move(continuation), start, end] {
        QString text, error;
        try {
            NovaTerm::HistoryReadCursor cursor(history, [&] { return promise->isCanceled(); });
            for (int row = start.row; row <= end.row && !promise->isCanceled(); ++row) {
                const auto displayIndex = layout.size() + row;
                if (row < 0 && displayIndex < 0)
                    throw std::runtime_error("history selection expired");
                const DisplayLine* display = row < 0 ? &layout[displayIndex] : nullptr;
                const bool continued = row < 0 ? display && display->wrapIndex > 0
                    : row < screen.rows && continuation[std::size_t(row)];
                if (row > start.row && !continued) {
                    while (text.endsWith(u' '))
                        text.chop(1);
                    text += QLatin1Char('\n');
                }
                NovaTerm::PinnedHistoryLine logical;
                if (display) {
                    const auto documentRow = history.rowForLineId(display->lineId);
                    logical = cursor.lineAt(documentRow);
                    if (!logical)
                        throw std::runtime_error(logical.error().empty() ? "history is unavailable" : logical.error());
                }
                const int first = row == start.row ? start.col : 0;
                const int last = row == end.row ? end.col : screen.columns - 1;
                for (int col = first; col <= last; ++col) {
                    if ((col & 255) == 0 && promise->isCanceled()) break;
                    const NovaTerm::Cell* cell = nullptr;
                    if (display) {
                        const auto index = display->startCell + col;
                        if (index >= display->endCell || index >= isize(logical->cells.size()))
                            break;
                        cell = &logical->cells[std::size_t(index)];
                    } else {
                        cell = screen.cellAt(row, col);
                    }
                    if (!cell || cell->isWideContinuation() || cell->wrapPadding)
                        continue;
                    if (!cell->chars[0])
                        text += QLatin1Char(' ');
                    for (auto cp : cell->chars) {
                        if (!cp) break;
                        text += QChar::fromUcs4(cp);
                    }
                    // 超额明确失败，不能把截断文本写成成功复制。
                    if (text.size() > 32 * 1024 * 1024) throw std::runtime_error("selection exceeds 64 MiB text limit");
                }
            }
            while (text.endsWith(u' '))
                text.chop(1);
        } catch (const std::exception& e) { error = QString::fromUtf8(e.what()); }
          catch (...) { error = QStringLiteral("history copy failed"); }
        if (!promise->isCanceled()) promise->addResult(qMakePair(text, error));
        promise->finish();
    };
    if (background) {
        QThreadPool::globalInstance()->start([copy = std::move(copy)] {
            setCurrentThreadName("nvterm-copy");
            copy();
        });
    } else {
        copy();
    }
    return future;
}

} // namespace NovaTerm
