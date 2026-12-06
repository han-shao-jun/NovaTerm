/**
 * @file   ScrollbackBuffer.h
 * @brief  滚动历史缓冲外观层。
 *
 * libvterm 与现有渲染调用方使用本外观访问滚动历史。实际唯一后端是
 * ChunkedScrollback；本类不再额外维护已弃用的逐行环形缓冲。
 */
#pragma once
#include "core/scrollback/ChunkedScrollback.h"

#include <vector>

using ScrollbackCell = NovaTerm::Cell;

// libvterm 与现有渲染调用方使用的滚动历史外观。
// 唯一后端为 ChunkedScrollback；本类不双写已弃用的逐行环形缓冲。
class ScrollbackBuffer {
public:
    static constexpr int UnlimitedLines = int(NovaTerm::ChunkedScrollback::UnlimitedLines);
    explicit ScrollbackBuffer(int maxLines = UnlimitedLines);

    /**
     * @brief 推入一行 Cell（硬换行）。
     * @param cells 行内 Cell 数组，可以为 null（此时忽略）。
     * @param cols Cell 数量。
     */
    void pushLine(const NovaTerm::Cell* cells, int cols);

    /**
     * @brief 开始一次"分批推入"：返回可填充的行缓冲引用。
     *        调用方填完 cells 后调用 commitPushLine() 提交。
     * @param columns 逻辑列数。
     * @param storedColumns 实际存储列数（可能小于 columns）。
     */
    std::vector<NovaTerm::Cell>& beginPushLine(int columns, int storedColumns);

    /**
     * @brief 提交 beginPushLine 开始的行。
     * @param continuation 是否为前一行的软换行延续。
     * @param hardBreak 是否为硬换行（行尾有 \n）。
     */
    void commitPushLine(bool continuation = false, bool hardBreak = true);

    /**
     * @brief 反向取回紧邻活动屏幕顶部的那一行历史（libvterm sb_popline）。
     * @param cells 输出缓冲，至少 cols 个 Cell；不足部分补默认 Cell。
     * @param cols 活动屏幕列数，即一个屏幕行的宽度。
     * @param continuation 可选输出：取回行是否仍有前缀留在历史中。
     * @return true 表示取到一行；false 表示历史为空。
     */
    bool popLine(NovaTerm::Cell* cells, int cols, bool* continuation = nullptr);

    // ── 查询 ──
    int lineCount() const;                           // 当前存储行数
    NovaTerm::u64 version() const { return _storage.version(); }
    int columns() const { return _cols; }
    NovaTerm::PinnedHistoryCells lineAt(int index) const;   // index=0 是最旧的行
    NovaTerm::PinnedHistoryCells lineVectorAt(int index) const;
    /** @brief 调用方持有模型锁时获取拥有型行；活动行复制后交出。 */
    [[nodiscard]] NovaTerm::PinnedHistoryLine logicalLineAt(NovaTerm::isize index, NovaTerm::HistoryReadMode mode = NovaTerm::HistoryReadMode::Synchronous) const
    { return _storage.lineAt(index, mode); }
    void configureHistory(std::shared_ptr<NovaTerm::HistoryCompressionService> runtime,
                          NovaTerm::HistoryCompressionPolicy policy,
                          std::function<void()> wake) {
        _storage.setHistoryRuntime(std::move(runtime), std::move(wake));
        _storage.setCompressionPolicy(policy);
    }
    bool processHistory() { return _storage.processHistory(); }
    bool compressionAvailable() const { return _storage.compressionAvailable(); }
    [[nodiscard]] NovaTerm::u64 cacheGeneration() const noexcept { return _storage.cacheGeneration(); }
    NovaTerm::HistoryLineIndex lineInfoAt(NovaTerm::isize row) const { return _storage.lineInfoAt(row); }
    int maxLines() const { return _maxLines; }
    NovaTerm::ScrollbackSnapshot snapshot();
    bool prepareColdRange(NovaTerm::LineId first, NovaTerm::LineId last,
                          NovaTerm::isize maxChunks) const
    { return _storage.prepareColdRange(first, last, maxChunks); }
    // 尾部增量视图（转发到 ChunkedScrollback::tailFrom）。供渲染器增量维护
    // 显示布局，避免每批输出都构造全量快照。
    void tailFrom(NovaTerm::LineId sinceId, NovaTerm::isize maxLines,
                  NovaTerm::ScrollbackTail& out) const;
    NovaTerm::ScrollbackStatistics statistics() const;
    NovaTerm::LogPage readLog(const NovaTerm::LogRequest& request) const { return _storage.readLog(request); }

    // ── 修改 ──
    void setMaxLines(int max);
    void clear();

private:
    NovaTerm::ChunkedScrollback _storage;
    std::vector<ScrollbackCell> _pendingLine;  // beginPushLine 的临时缓冲
    int _maxLines;
    int _cols{0};
};
