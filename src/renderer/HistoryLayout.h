/**
 * @file HistoryLayout.h
 * @brief 显示行逻辑索引；头部淘汰不逐次移动保留历史。
 */
#pragma once
#include "core/scrollback/LineLayout.h"
#include <QVector>
#include <utility>

class HistoryLayout final
{
public:
    [[nodiscard]] qsizetype size() const { return _rows.size() - _head; }
    [[nodiscard]] bool isEmpty() const { return size() == 0; }
    [[nodiscard]] const NovaTerm::DisplayLine& operator[](qsizetype index) const
    { return _rows[_head + index]; }
    [[nodiscard]] const NovaTerm::DisplayLine& constLast() const
    { return _rows.constLast(); }
    void clear() { _rows.clear(); _head = 0; }
    void push_back(const NovaTerm::DisplayLine& row) { _rows.push_back(row); }
    HistoryLayout& operator=(QVector<NovaTerm::DisplayLine>&& rows)
    { _rows = std::move(rows); _head = 0; return *this; }
    void remove(qsizetype first, qsizetype count)
    {
        Q_ASSERT(first >= 0 && count >= 0 && first + count <= size());
        if (first != 0) {
            _rows.remove(_head + first, count);
            return;
        }
        _head += count;
        if (_head == _rows.size()) {
            clear();
        } else if (_head >= CompactThreshold && _head >= _rows.size() / 2) {
            _rows.remove(0, _head);
            _head = 0;
        }
    }
    void applyTail(const NovaTerm::ScrollbackTail& tail, int columns)
    {
        // ── 头部淘汰：首行 ID 前移说明老行已被逐出，删掉它们的显示行 ──
        qsizetype evicted = 0;
        while (evicted < size()
               && (*this)[evicted].lineId < tail.firstLineId) {
            ++evicted;
        }
        if (evicted > 0)
            remove(0, evicted);

        // ── 尾部对齐 + 重折：删掉 lineId >= fromLineId 的显示行，再对 tail.lines
        //    逐条重折追加。这一步统一覆盖两种尾部变化：
        //    ① 尾条被 appendContinuation/sb_popline 原地改写（fromLineId ==
        //       lastLaidOut），丢弃旧显示行后按新内容重折；
        //    ② 尾行被 sb_popline 整条取回活动屏幕（屏幕变高）——被取回行的 id 全
        //       大于 fromLineId，会在此删除且不在 tail.lines 中，不会被重新加回。
        //    因此屏幕变高（行数变化）只做增量修正、不触发重排，与列宽变化区分开。──
        qsizetype tailStart = size();
        while (tailStart > 0
               && (*this)[tailStart - 1].lineId >= tail.fromLineId) {
            --tailStart;
        }
        remove(tailStart, size() - tailStart);

        for (const NovaTerm::LogicalLine& line : tail.lines) {
            for (const NovaTerm::DisplayLine& displayLine :
                 NovaTerm::LineLayout::wrapLine(line, columns))
                push_back(displayLine);
        }
    }

    // 找到包含指定逻辑格的显示行。行已淘汰时返回 -1。
    [[nodiscard]] qsizetype findCell(NovaTerm::LineId id, NovaTerm::isize cell) const
    {
        qsizetype first = 0, last = size();
        while (first < last) {
            const auto mid = first + (last - first) / 2;
            const auto& row = (*this)[mid];
            if (row.lineId < id || (row.lineId == id && row.startCell <= cell))
                first = mid + 1;
            else
                last = mid;
        }
        return first > 0 && (*this)[first - 1].lineId == id ? first - 1 : -1;
    }
private:
    static constexpr qsizetype CompactThreshold = 4096;
    QVector<NovaTerm::DisplayLine> _rows;
    qsizetype _head{0};
};
