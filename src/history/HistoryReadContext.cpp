/** @file HistoryReadContext.cpp
 * @brief 缓存/pin 统一记账；缓存淘汰不使句柄失效。
 */
#include "HistoryReadContext.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <list>
#include <mutex>
#include <algorithm>
namespace NovaTerm {
namespace {
using Charge = std::shared_ptr<std::atomic<std::size_t>>;

struct DecodedEntry {
    std::shared_ptr<std::condition_variable> available;
    Charge process;
    Charge store;
    std::weak_ptr<const EncodedHistoryBlock> block;
    std::vector<LogicalLine> lines;
    std::size_t bytes{0};

    // 仅在发布共享句柄之前或析构期间归还额度。
    void releaseBytes(std::size_t amount)
    {
        process->fetch_sub(amount);
        store->fetch_sub(amount);
        bytes -= amount;
        available->notify_all();
    }

    ~DecodedEntry()
    {
        std::vector<LogicalLine>().swap(lines);
        if (bytes)
            releaseBytes(bytes);
    }
};

std::size_t scratchBytes(const EncodedHistoryBlock& block)
{
    return block.encoding == HistoryEncoding::Lz4 ? std::size_t(block.serializedBytes) : 0;
}

std::size_t decodeCharge(const EncodedHistoryBlock& block)
{
    return std::size_t(block.decodedBytes) + sizeof(DecodedEntry) + 256 + scratchBytes(block);
}

// 必须在持有 HistoryResources::State::mutex 时调用：
// 当 LRU 是唯一持有者（use_count == 1）时，其他线程无法在锁外拿到新的拷贝，
// 因而可安全淘汰且缓存命中路径零额外堆分配。
bool isEntryPinnedByCaller(const std::shared_ptr<DecodedEntry>& entry)
{
    return entry.use_count() > 1;
}
} // namespace

struct HistoryResources::State {
    explicit State(HistoryResourceLimits value) : limits(value), reserved(value.workerSlotBytes) {}
    HistoryResourceLimits limits;
    mutable std::mutex mutex;
    std::shared_ptr<std::condition_variable> available{std::make_shared<std::condition_variable>()};
    Charge payload{std::make_shared<std::atomic<std::size_t>>(0)};
    Charge decoded{std::make_shared<std::atomic<std::size_t>>(0)};
    std::size_t reserved{0};
    u64 hits{0};
    u64 misses{0};
    u64 busy{0};
    u64 errors{0};
    std::list<std::shared_ptr<DecodedEntry>> lru;
    struct InFlight {
        std::weak_ptr<const EncodedHistoryBlock> block;
        Charge store;
    };
    std::vector<InFlight> loading;

    void trim()
    {
        for (auto it = lru.begin(); it != lru.end();) {
            if (!isEntryPinnedByCaller(*it)) {
                it = lru.erase(it);
            } else {
                ++it;
            }
        }
    }

    // 在资源锁内评估可回收额度；只有 worker 实际申请时才淘汰。
    bool canDecodeAfterTrim(const Charge& store, std::size_t bytes) const
    {
        if (bytes > limits.processDecodedBytes || bytes > limits.storeDecodedBytes)
            return false;
        auto processUsed = decoded->load();
        auto storeUsed = store->load();
        const auto fits = [&] {
            return processUsed <= limits.processDecodedBytes - bytes
                && storeUsed <= limits.storeDecodedBytes - bytes;
        };
        if (fits())
            return true;
        for (const auto& entry : lru) {
            if (isEntryPinnedByCaller(entry))
                continue;
            processUsed -= entry->bytes;
            if (entry->store == store)
                storeUsed -= entry->bytes;
            if (fits())
                return true;
        }
        return false;
    }

    // LRU 表头最旧。单终端额度只回收该终端，进程额度可跨终端回收。
    void evictTo(const Charge& account, std::size_t target)
    {
        for (auto it = lru.begin(); account->load() > target && it != lru.end();) {
            if ((account == decoded || (*it)->store == account) && !isEntryPinnedByCaller(*it))
                it = lru.erase(it);
            else
                ++it;
        }
    }

    bool acquire(const Charge& store, std::size_t bytes)
    {
        if (bytes > limits.processDecodedBytes || bytes > limits.storeDecodedBytes) {
            return false;
        }
        const auto storeTarget = limits.storeDecodedBytes - bytes;
        const auto processTarget = limits.processDecodedBytes - bytes;
        if (store->load() > storeTarget || decoded->load() > processTarget) {
            if (!canDecodeAfterTrim(store, bytes)) {
                ++busy;
                return false;
            }
            evictTo(store, storeTarget);
            evictTo(decoded, processTarget);
        }
        decoded->fetch_add(bytes);
        store->fetch_add(bytes);
        return true;
    }
};

struct HistoryReadContext::State {
    explicit State(std::shared_ptr<HistoryResources::State> value) : resources(std::move(value)) {}
    ~State()
    {
        std::lock_guard<std::mutex> lock(resources->mutex);
        resources->reserved -= resources->limits.parserSlotBytes;
    }
    std::shared_ptr<HistoryResources::State> resources;
    Charge decoded{std::make_shared<std::atomic<std::size_t>>(0)};
    // Parser 专用解码槽占用标记：使用原子布尔而非入堆的 unique_lock<mutex>，
    // 即使句柄被跨线程释放也完全安全且无 UB。
    std::atomic<bool> parserSlotBusy{false};
    std::mutex callbacks;
    std::function<bool(std::shared_ptr<const EncodedHistoryBlock>)> coldRequest;
    std::function<void()> wake;
    struct ColdRead {
        std::weak_ptr<const EncodedHistoryBlock> block;
        HistoryReadStatus status{HistoryReadStatus::Pending};
        std::string error;
    };
    std::vector<ColdRead> cold;

    struct ParserDecodedBlock {
        std::shared_ptr<State> state;
        std::vector<LogicalLine> lines;

        ~ParserDecodedBlock()
        {
            // 显式先释放行内存，再归还 Parser 预留槽，不依赖成员逆序析构。
            std::vector<LogicalLine>().swap(lines);
            if (state) {
                state->parserSlotBusy.store(false, std::memory_order_release);
            }
        }
    };
};

HistoryResources::HistoryResources(HistoryResourceLimits limits)
    : _state(std::make_shared<State>(limits))
{
}

HistoryResources::~HistoryResources() = default;

std::shared_ptr<HistoryReadContext> HistoryResources::createContext()
{
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        if (_state->limits.parserSlotBytes < 3 * 1024 * 1024
            || _state->limits.workerSlotBytes < 4 * 1024 * 1024) {
            return {};
        }
        if (_state->reserved > _state->limits.temporaryBytes
            || _state->limits.parserSlotBytes > _state->limits.temporaryBytes - _state->reserved) {
            return {};
        }
        _state->reserved += _state->limits.parserSlotBytes;
    }
    // 构造失败在锁外回收；State 析构会自行取得预算锁。
    std::unique_ptr<HistoryReadContext> context;
    try {
        context.reset(new HistoryReadContext(_state));
    } catch (...) {
        std::lock_guard<std::mutex> lock(_state->mutex);
        _state->reserved -= _state->limits.parserSlotBytes;
        throw;
    }
    return std::shared_ptr<HistoryReadContext>(std::move(context));
}

HistoryResourceStatistics HistoryResources::statistics() const
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    HistoryResourceStatistics stats;
    stats.decodedBytes = _state->decoded->load();
    stats.payloadResidentBytes = _state->payload->load();
    stats.reservedTemporaryBytes = _state->reserved;
    stats.pinnedDecodedBytes = stats.decodedBytes;
    for (const auto& entry : _state->lru) {
        if (!isEntryPinnedByCaller(entry)) {
            stats.pinnedDecodedBytes -= entry->bytes;
        }
    }
    stats.cacheHits = _state->hits;
    stats.cacheMisses = _state->misses;
    stats.busyReads = _state->busy;
    stats.decodeErrors = _state->errors;
    return stats;
}

std::shared_ptr<HistoryAllocationCharge> HistoryResources::trackPayload(std::size_t bytes)
{
    auto charge = std::make_shared<HistoryAllocationCharge>(_state->payload);
    charge->set(bytes);
    return charge;
}

void HistoryResources::trim()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    _state->trim();
}

HistoryReadContext::HistoryReadContext(std::shared_ptr<HistoryResources::State> resources)
    : _state(std::make_shared<State>(std::move(resources)))
{
}

HistoryReadContext::~HistoryReadContext() = default;

HistoryResourceStatistics HistoryReadContext::statistics() const
{
    const auto& resources = _state->resources;
    std::lock_guard<std::mutex> lock(resources->mutex);
    HistoryResourceStatistics stats;
    stats.decodedBytes = _state->decoded->load();
    stats.pinnedDecodedBytes = stats.decodedBytes;
    for (const auto& entry : resources->lru) {
        if (entry->store == _state->decoded && !isEntryPinnedByCaller(entry)) {
            stats.pinnedDecodedBytes -= entry->bytes;
        }
    }
    stats.reservedTemporaryBytes = resources->limits.parserSlotBytes;
    return stats;
}

PinnedHistoryChunk HistoryReadContext::readChunk(
    std::shared_ptr<const EncodedHistoryBlock> block, HistoryReadMode mode)
{
    if (!block || block->index.empty()) {
        return {};
    }
    if (block->decodedBytes > 1024 * 1024 || block->serializedBytes > 1024 * 1024) {
        return PinnedHistoryChunk(HistoryReadStatus::DecodeError, "history size limit");
    }
    const auto resources = _state->resources;
    bool canQueue = true;
    {
        std::lock_guard<std::mutex> lock(resources->mutex);
        for (auto it = resources->lru.begin(); it != resources->lru.end(); ++it) {
            if ((*it)->block.lock() == block && (*it)->store == _state->decoded) {
                auto entry = *it;
                resources->lru.splice(resources->lru.end(), resources->lru, it);
                ++resources->hits;
                const auto* data = entry->lines.data();
                const auto count = isize(entry->lines.size());
                return {std::move(entry), data, count};
            }
        }
        ++resources->misses;
        if (mode == HistoryReadMode::CacheOnly)
            canQueue = resources->canDecodeAfterTrim(_state->decoded, decodeCharge(*block));
    }
    if (mode == HistoryReadMode::CacheOnly) {
        std::lock_guard<std::mutex> lock(_state->callbacks);
        _state->cold.erase(
            std::remove_if(_state->cold.begin(), _state->cold.end(),
                [](const auto& item) { return item.block.expired(); }),
            _state->cold.end());
        auto found = std::find_if(_state->cold.begin(), _state->cold.end(),
            [&](const auto& item) { return item.block.lock() == block; });
        if (found != _state->cold.end()) {
            return PinnedHistoryChunk(found->status, found->error);
        }
        if (!canQueue || _state->cold.size() >= 32) {
            return PinnedHistoryChunk(HistoryReadStatus::Busy);
        }
        _state->cold.push_back({block, HistoryReadStatus::Pending, {}});
        const bool queued = _state->coldRequest && _state->coldRequest(block);
        if (!queued) {
            _state->cold.pop_back();
        }
        return PinnedHistoryChunk(queued ? HistoryReadStatus::Pending : HistoryReadStatus::Busy);
    }

    // Parser 使用预留槽，绝不等待 worker 或共享缓存额度。
    if (mode == HistoryReadMode::Parser) {
        if (_state->parserSlotBusy.load(std::memory_order_acquire)) {
            return PinnedHistoryChunk(HistoryReadStatus::Busy);
        }
        // 先完成控制块分配再置位槽标记，避免分配抛异常时槽位永久卡在 busy。
        auto owner = std::make_shared<State::ParserDecodedBlock>();
        if (_state->parserSlotBusy.exchange(true, std::memory_order_acq_rel)) {
            return PinnedHistoryChunk(HistoryReadStatus::Busy);
        }
        owner->state = _state;
        auto result = ScrollbackBlockCodec::decode(*block);
        if (!result) {
            std::lock_guard<std::mutex> lock(resources->mutex);
            ++resources->errors;
            return PinnedHistoryChunk(HistoryReadStatus::DecodeError, result.error);
        }
        owner->lines = std::move(result.lines);
        const auto* data = owner->lines.data();
        const auto count = isize(owner->lines.size());
        return {std::move(owner), data, count};
    }

    struct LoadingGuard {
        explicit LoadingGuard(HistoryResources::State& value) : resources(value) {}
        HistoryResources::State& resources;
        std::shared_ptr<const EncodedHistoryBlock> block;
        Charge store;
        ~LoadingGuard()
        {
            if (!block) {
                return;
            }
            std::lock_guard<std::mutex> lock(resources.mutex);
            const auto match = [this](const auto& item) {
                return item.block.lock() == block && item.store == store;
            };
            resources.loading.erase(
                std::remove_if(resources.loading.begin(), resources.loading.end(), match),
                resources.loading.end());
            resources.available->notify_all();
        }
    } loading{*resources};

    auto entry = std::make_shared<DecodedEntry>();
    {
        // 同步 worker 的序列化缓冲也计入解码额度；同块并发最终合并进 LRU。
        const auto charge = decodeCharge(*block);
        std::lock_guard<std::mutex> lock(resources->mutex);
        for (const auto& item : resources->loading) {
            if (item.block.lock() == block && item.store == _state->decoded) {
                return PinnedHistoryChunk(HistoryReadStatus::Busy);
            }
        }
        if (!resources->acquire(_state->decoded, charge)) {
            return PinnedHistoryChunk(HistoryReadStatus::Busy);
        }
        entry->process = resources->decoded;
        entry->store = _state->decoded;
        entry->available = resources->available;
        entry->bytes = charge;
        const auto store = _state->decoded;
        resources->loading.push_back({block, store});
        // 注册成功后只复制已有句柄，避免在持锁期间分配清理对象。
        loading.block = block;
        loading.store = store;
    }
    auto result = ScrollbackBlockCodec::decode(*block);
    if (!result) {
        std::lock_guard<std::mutex> lock(resources->mutex);
        ++resources->errors;
        return PinnedHistoryChunk(HistoryReadStatus::DecodeError, result.error);
    }
    // decode 返回时 LZ4 临时缓冲已析构；仅行数据及条目开销随句柄继续计费。
    if (const auto scratch = scratchBytes(*block))
        entry->releaseBytes(scratch);
    entry->lines = std::move(result.lines);
    entry->block = std::move(block);
    if (mode == HistoryReadMode::Sequential) {
        const auto* data = entry->lines.data();
        const auto count = isize(entry->lines.size());
        return {std::move(entry), data, count};
    }
    {
        std::lock_guard<std::mutex> lock(resources->mutex);
        for (auto it = resources->lru.begin(); it != resources->lru.end(); ++it) {
            if ((*it)->block.lock() == entry->block.lock() && (*it)->store == entry->store) {
                auto existing = *it;
                resources->lru.splice(resources->lru.end(), resources->lru, it);
                const auto* data = existing->lines.data();
                const auto count = isize(existing->lines.size());
                return {std::move(existing), data, count};
            }
        }
        resources->lru.push_back(entry);
    }
    const auto* data = entry->lines.data();
    const auto count = isize(entry->lines.size());
    return {std::move(entry), data, count};
}

PinnedHistoryChunk HistoryReadContext::readSequentialChunk(
    const std::shared_ptr<const EncodedHistoryBlock>& block, const std::function<bool()>& cancelled)
{
    const auto& resources = _state->resources;
    for (;;) {
        auto chunk = readChunk(block, HistoryReadMode::Sequential);
        if (chunk.status() != HistoryReadStatus::Busy || cancelled())
            return chunk;
        const auto charge = decodeCharge(*block);
        if (charge > resources->limits.storeDecodedBytes || charge > resources->limits.processDecodedBytes)
            return PinnedHistoryChunk(HistoryReadStatus::DecodeError, "history block exceeds decode budget");

        std::unique_lock<std::mutex> lock(resources->mutex);
        // 缓存命中不需要新额度。外部缓存 pin 释放与调用方取消均可不经过资源锁，
        // 因此为这两类状态保留有界复核，其他额度归还和解码完成直接通知。
        resources->available->wait_for(lock, std::chrono::milliseconds(50), [&] {
            const auto sameBlock = [&](const auto& entry) {
                return entry->store == _state->decoded && entry->block.lock() == block;
            };
            if (std::any_of(resources->lru.begin(), resources->lru.end(), sameBlock))
                return true;
            for (const auto& loading : resources->loading) {
                if (loading.store == _state->decoded && loading.block.lock() == block)
                    return false;
            }
            return resources->canDecodeAfterTrim(_state->decoded, charge);
        });
        lock.unlock();
        if (cancelled())
            return chunk;
    }
}

PinnedHistoryLine HistoryReadContext::read(
    std::shared_ptr<const EncodedHistoryBlock> block, isize row, HistoryReadMode mode)
{
    if (!block || row < 0 || std::size_t(row) >= block->index.size()) {
        return {};
    }
    return readChunk(std::move(block), mode).lineAt(row);
}

PinnedHistoryLine HistoryReadContext::copy(const LogicalLine& line)
{
    auto entry = std::make_shared<DecodedEntry>();
    const auto resources = _state->resources;
    {
        std::lock_guard<std::mutex> lock(resources->mutex);
        const auto charge = std::size_t(line.byteSize()) + sizeof(DecodedEntry) + 128;
        if (!resources->acquire(_state->decoded, charge)) {
            return PinnedHistoryLine(HistoryReadStatus::Busy);
        }
        entry->process = resources->decoded;
        entry->store = _state->decoded;
        entry->available = resources->available;
        entry->bytes = charge;
    }
    entry->lines.push_back(line);
    const auto* ptr = &entry->lines.front();
    return {std::move(entry), ptr};
}

void HistoryReadContext::cancelCold()
{
    std::lock_guard<std::mutex> lock(_state->callbacks);
    _state->cold.clear();
}

void HistoryReadContext::completeCold(
    const std::shared_ptr<const EncodedHistoryBlock>& block, const PinnedHistoryLine& result)
{
    std::lock_guard<std::mutex> lock(_state->callbacks);
    auto found = std::find_if(_state->cold.begin(), _state->cold.end(),
        [&](const auto& item) { return item.block.lock() == block; });
    if (found == _state->cold.end()) {
        return;
    }
    if (result || result.status() == HistoryReadStatus::Busy) {
        _state->cold.erase(found);
    } else {
        found->status = result.status();
        found->error = result.error();
    }
}

void HistoryReadContext::setColdRequest(
    std::function<bool(std::shared_ptr<const EncodedHistoryBlock>)> request)
{
    std::lock_guard<std::mutex> lock(_state->callbacks);
    _state->coldRequest = std::move(request);
}

void HistoryReadContext::setWake(std::function<void()> wake)
{
    std::lock_guard<std::mutex> lock(_state->callbacks);
    _state->wake = std::move(wake);
}

void HistoryReadContext::revokeWake()
{
    std::lock_guard<std::mutex> lock(_state->callbacks);
    _state->wake = {};
    _state->coldRequest = {};
}

void HistoryReadContext::notify()
{
    std::lock_guard<std::mutex> lock(_state->callbacks);
    if (_state->wake) {
        _state->wake();
    }
}
} // namespace NovaTerm
