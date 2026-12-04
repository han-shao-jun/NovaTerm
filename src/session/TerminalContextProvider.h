/** @file TerminalContextProvider.h
 *  @brief 会话文本上下文提供器；按需采样 Core，不访问 Renderer 或原始字节流。
 */
#pragma once
#include "TerminalStateCache.h"
#include "core/terminal/TerminalCore.h"
#include <QPointer>
#include <QtGlobal>
#include <chrono>

namespace NovaTerm {
/** @brief 上下文读取是否允许退回 Parser 按需发布的不可变快照。
 *
 * 默认启用。仅在需要对比旧 try-read 行为时，把该环境变量置 0 显式退回；
 * 生产路径不再读它做取数分岔。集中在此避免 Provider、McpService、McpAccess
 * 三处各自解析同一环境变量。
 *
 * @note 判据只接受「未设置」或「可解析且非 0」。qEnvironmentVariableIntValue
 * 对无法解析的值返回 0，因此 `false` / `off` / 乱码都会静默退回旧路径；方向是
 * 保守的（退回更严格的纯 try-read），但与「置 0 才退回」的注释不完全一致。
 * @note 变量名只出现一次：同一表达式里写两遍时，任一处拼错都会因短路或
 * 解析失败而永久改变默认行为，且不产生任何编译或测试信号。
 */
[[nodiscard]] inline bool publishedContextSnapshotEnabled()
{
    static constexpr char EnvName[] = "NOVATERM_MCP_PUBLISHED_SNAPSHOT";
    // 一次读取同时判空与非 0，避免两次环境表查找，也避免名字重复。
    const QByteArray value = qgetenv(EnvName);
    return value.isEmpty() || value.toInt() != 0;
}
} // namespace NovaTerm

/** @note 在所属 Session 线程调用；返回值独立拥有数据，可交给 Agent。 */
class TerminalContextProvider final
{
public:
    /** @brief 不含客户端进度的不可变基础摘要；各消费者独立筛选 revision。 */
    struct Snapshot {
        NovaTerm::TerminalState state;
        std::vector<TerminalStateCache::Entry> entries;
        NovaTerm::u64 cacheFloor{0};
        NovaTerm::u64 resetRevision{0};
        NovaTerm::u64 suppressedDuplicates{0};
        std::chrono::system_clock::time_point capturedAt{};
    };
    explicit TerminalContextProvider(TerminalCore* core) : _core(core) {}
    /** @brief 屏幕匹配只采集活动屏幕及其软换行前缀。 */
    [[nodiscard]] std::shared_ptr<const NovaTerm::PublishedTerminalState> tryScreen()
    {
        if (!_core) return {};
        const auto generation = _core->cacheGeneration();
        auto screen = _core->tryTerminalState(0, TerminalStateCache::MaxBytes,
            TerminalStateCache::MaxLines, false);
        if (!screen) return publishedSnapshot(generation);
        if (screen->cacheGeneration != generation || generation != _core->cacheGeneration()) return {};
        return std::make_shared<const NovaTerm::PublishedTerminalState>(
            NovaTerm::PublishedTerminalState{std::move(*screen), std::chrono::system_clock::now()});
    }
    /** @brief 取当前有界摘要；先直接 try-read，模型忙时退到 Parser 发布的不可变快照。
     *
     * 顺序很重要：try-read 是非阻塞 try-lock，模型空闲时总能取到**最新**数据，
     * 所以它是主路径；只有在持续输出把模型锁占满、try-read 失败时，才用发布物
     * 兜底，从而消除 read starvation（不再直接返回 Busy）。发布物带硬性年龄上限，
     * 避免解析器停摆后把很久以前的快照当成当前数据。两条路径都不阻塞 GUI。 */
    [[nodiscard]] std::shared_ptr<const Snapshot> trySnapshot()
    {
        if (!_core)
            return {};
        const auto generation = _core->cacheGeneration();
        if (_initialized && _state.cacheGeneration != generation)
            invalidateCache();
        auto next = _core->tryTerminalState(_historyId,
            TerminalStateCache::MaxBytes, TerminalStateCache::MaxLines);
        if (next) {
            if (next->cacheGeneration != generation
                || next->cacheGeneration != _core->cacheGeneration()) {
                invalidateCache();
                return {};
            }
            if (next->historyIncomplete())
                return partialSnapshot(std::move(*next), std::chrono::system_clock::now());
            if (!_snapshot || !_initialized || next->revision != _state.revision
                || next->cacheGeneration != _state.cacheGeneration)
                acceptState(std::move(*next));
            _capturedAt = std::chrono::system_clock::now();
        } else {
            const auto published = publishedSnapshot(generation);
            if (!published) return {};
            // 只接受前进的 revision。发布物是「请求时」的快照，可能落后于上一次
            // 成功的 try-read；接受更旧的 revision 会走 acceptState 的回退分支清空
            // 缓存，而 _historyId 不随之归零，缓存无法重建。
            if (_snapshot && published->state.revision <= _state.revision) {
                // 没有更新可取：沿用既有快照，不伪造 capturedAt。
                if (_snapshot && _snapshot->state.cacheGeneration == _core->cacheGeneration())
                    return _snapshot;
                return {};
            }
            if (published->state.historyIncomplete())
                return partialSnapshot(published->state, published->capturedAt);
            acceptState(published->state);
            _capturedAt = published->capturedAt;
        }
        if (!_snapshot) {
            auto snapshot = std::make_shared<Snapshot>();
            snapshot->state = _state;
            snapshot->entries.assign(_cache.entries().begin(), _cache.entries().end());
            snapshot->cacheFloor = _cache.floor();
            snapshot->resetRevision = _resetRevision;
            snapshot->suppressedDuplicates = _cache.duplicates();
            snapshot->capturedAt = _capturedAt;
            _snapshot = std::move(snapshot);
        }
        if (_snapshot->state.cacheGeneration != _core->cacheGeneration()) {
            invalidateCache();
            return {};
        }
        return _snapshot;
    }

private:
    /** @brief 可被沿用的发布物最大年龄。发布只在模型忙时使用，而模型忙意味着
     *  解析器仍在提交，发布物会按 250 ms 闸门持续刷新；该上限只是解析器停摆时
     *  的兜底闸门，宁可返回 Busy 也不把旧快照当当前数据。 */
    static constexpr std::chrono::seconds MaxPublishAge{2};

    [[nodiscard]] std::shared_ptr<const NovaTerm::PublishedTerminalState> publishedSnapshot(
        NovaTerm::u64 generation) const
    {
        if (!NovaTerm::publishedContextSnapshotEnabled()) return {};
        const auto published = _core->requestPublishedTerminalState(_historyId);
        if (!published || published->state.cacheGeneration != generation
            || generation != _core->cacheGeneration()) return {};
        const auto age = std::chrono::system_clock::now() - published->capturedAt;
        return age >= std::chrono::seconds(0) && age <= MaxPublishAge ? published : nullptr;
    }

    [[nodiscard]] std::shared_ptr<const Snapshot> partialSnapshot(NovaTerm::TerminalState screen,
        std::chrono::system_clock::time_point capturedAt) const
    {
        if (screen.cacheGeneration != _core->cacheGeneration()) return {};
        auto snapshot = std::make_shared<Snapshot>();
        snapshot->state = std::move(screen);
        snapshot->capturedAt = capturedAt;
        return snapshot;
    }

    void invalidateCache()
    {
        _cache.clear();
        _historyId = 0;
        _snapshot.reset();
    }

    void acceptState(NovaTerm::TerminalState next)
    {
        if (_initialized && (next.alternateScreen != _state.alternateScreen
                             || next.cacheGeneration != _state.cacheGeneration
                             || next.revision < _state.revision)) {
            invalidateCache();
            _resetRevision = next.revision;
        }
        if (!next.alternateScreen) {
            for (const auto& line : next.recentOutput) {
                if (line.id <= _historyId)
                    continue;
                _cache.append(next.revision, line.text);
                _historyId = std::max(_historyId, line.id);
            }
            // 光标所在行可能被 CR 改写，只在活动屏幕展示，不累积版本。
            for (const auto& line : next.viewport) {
                if (line.complete)
                    _cache.append(next.revision, line.text);
            }
        }
        next.recentOutput.clear();
        _state = std::move(next);
        _initialized = true;
        _snapshot.reset();
    }
    QPointer<TerminalCore> _core;
    TerminalStateCache _cache;
    NovaTerm::TerminalState _state;
    NovaTerm::u64 _historyId{0};
    NovaTerm::u64 _resetRevision{0};
    bool _initialized{false};
    std::chrono::system_clock::time_point _capturedAt{};
    std::shared_ptr<const Snapshot> _snapshot;
};
