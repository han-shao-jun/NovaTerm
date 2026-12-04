/** @file HistoryCompressionService.cpp
 * @brief 单 worker、公平轮转、有界任务与完成 mailbox；不访问宿主对象。
 */
#include "HistoryCompressionService.h"
#include "core/scrollback/ScrollbackChunk.h"
#include "core/ThreadNaming.h"
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace NovaTerm {
struct HistoryCompressionService::Impl {
    explicit Impl(HistoryResourceLimits limits) : resources(limits) {}

    struct Task {
        std::shared_ptr<HistoryRegistration> registration;
        ScrollbackChunkPtr source;
        std::shared_ptr<const EncodedHistoryBlock> decode;
        u64 epoch{0};
        std::size_t charge{0};
    };

    HistoryResources resources;
    mutable std::mutex mutex;
    std::condition_variable changed;
    // 冷读与后台压缩分列排队：冷读始终优先，各自内部按存储轮转。
    std::deque<Task> pendingDecodes;
    std::deque<Task> pendingCompresses;
    std::vector<std::weak_ptr<HistoryRegistration>> registrations;
    HistoryServiceStatistics stats;
    u64 nextDiagnostic{1};
    std::unordered_map<u64, std::pair<std::size_t, std::size_t>> diagnostics;
    HistoryRegistration* previous{nullptr};
    bool stopping{false};
    std::thread worker;

    std::size_t pendingCount() const
    {
        return pendingDecodes.size() + pendingCompresses.size();
    }

    void release(HistoryRegistration& registration, std::size_t charge)
    {
        --stats.outstandingTasks;
        --registration._outstanding;
        stats.queuedSourceBytes -= charge;
    }

    Task takeNextFrom(std::deque<Task>& queue)
    {
        auto it = std::find_if(queue.begin(), queue.end(),
            [this](const Task& item) { return item.registration.get() != previous; });
        if (it == queue.end()) {
            it = queue.begin();
        }
        Task task = std::move(*it);
        queue.erase(it);
        previous = task.registration.get();
        return task;
    }

    void discardPending(std::deque<Task>& queue, const std::shared_ptr<HistoryRegistration>& target)
    {
        for (auto it = queue.begin(); it != queue.end();) {
            if (it->registration == target) {
                release(*it->registration, it->charge);
                it = queue.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool enqueue(Task task)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const bool isDecode = static_cast<bool>(task.decode);
        if (stopping || !task.registration->_active || stats.outstandingTasks >= 32
            || task.registration->_outstanding >= (isDecode ? 3u : 2u)
            || task.charge > 16 * 1024 * 1024 - stats.queuedSourceBytes) {
            ++stats.rejectedTasks;
            return false;
        }
        if (isDecode) {
            for (const auto& item : pendingDecodes) {
                if (item.registration == task.registration && item.decode == task.decode) {
                    return true;
                }
            }
        }
        task.epoch = task.registration->_epoch.load();
        ++stats.outstandingTasks;
        ++task.registration->_outstanding;
        stats.queuedSourceBytes += task.charge;
        if (isDecode) {
            pendingDecodes.push_back(std::move(task));
        } else {
            pendingCompresses.push_back(std::move(task));
        }
        stats.queueHighWater = (std::max)(stats.queueHighWater, pendingCount());
        changed.notify_one();
        return true;
    }

    void run()
    {
        setCurrentThreadName("nvterm-history");
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] {
                    return stopping || !pendingDecodes.empty() || !pendingCompresses.empty();
                });
                if (stopping) {
                    return;
                }
                // 可见视口的冷读优先；同优先级按存储轮转，压缩不占满冷读槽。
                task = !pendingDecodes.empty()
                    ? takeNextFrom(pendingDecodes)
                    : takeNextFrom(pendingCompresses);
            }
            HistoryCompletion result;
            result.source = task.source;
            result.epoch = task.epoch;
            try {
                if (task.epoch == task.registration->_epoch.load()) {
                    if (task.decode) {
                        const auto loaded = task.registration->_reader->read(
                            task.decode, 0, HistoryReadMode::Synchronous);
                        task.registration->_reader->completeCold(task.decode, loaded);
                        if (loaded.status() == HistoryReadStatus::DecodeError) {
                            result.error = loaded.error();
                        }
                    } else {
                        auto encoded = ScrollbackBlockCodec::encode(task.source->lines);
                        if (!encoded) {
                            result.error = encoded.error;
                        } else {
                            const auto cost = encoded.block.byteSize() + sizeof(ScrollbackChunk) + 64;
                            const auto raw = std::size_t(task.source->byteSize);
                            if (cost + 4096 <= raw && cost <= raw - raw / 8) {
                                encoded.block.originalCharge = raw;
                                result.encoded = std::make_shared<const EncodedHistoryBlock>(
                                    std::move(encoded.block));
                            }
                        }
                    }
                }
            } catch (const std::exception& e) {
                result.error = e.what();
            } catch (...) {
                result.error = "unknown history worker failure";
            }
            bool notify = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!result.error.empty()) {
                    ++stats.failures;
                } else if (result.encoded) {
                    ++stats.compressedBlocks;
                } else if (!task.decode) {
                    ++stats.skippedBlocks;
                }
                if (!stopping && task.registration->_active
                    && task.epoch == task.registration->_epoch.load()) {
                    if (!task.decode) {
                        // 完成 payload 共用 4 MiB worker 预留中的 1 MiB；其余
                        // 空间留给当前单块编码峰值。满即保留原块，不额外分配。
                        if (result.encoded
                            && result.encoded->byteSize() > 1024 * 1024 - stats.queuedResultBytes) {
                            result.encoded.reset();
                            ++stats.skippedBlocks;
                        }
                        if (result.encoded) {
                            stats.queuedResultBytes += result.encoded->byteSize();
                        }
                        task.registration->_results.push_back(std::move(result));
                    } else {
                        release(*task.registration, task.charge);
                    }
                    notify = true;
                } else {
                    release(*task.registration, task.charge);
                }
            }
            if (notify) {
                task.registration->_reader->notify();
            }
        }
    }
};

HistoryCompressionService::HistoryCompressionService(HistoryResourceLimits limits)
    : _impl(std::make_shared<Impl>(limits))
{
    _impl->worker = std::thread([impl = _impl] { impl->run(); });
}

HistoryCompressionService::~HistoryCompressionService()
{
    stop();
}

std::shared_ptr<HistoryRegistration> HistoryCompressionService::registerStore(
    std::function<void()> wake)
{
    auto context = _impl->resources.createContext();
    if (!context) {
        return {};
    }
    auto registration = std::make_shared<HistoryRegistration>();
    registration->_reader = context;
    context->setWake(std::move(wake));
    std::weak_ptr<Impl> weakImpl = _impl;
    std::weak_ptr<HistoryRegistration> weakReg = registration;
    context->setColdRequest([weakImpl, weakReg](std::shared_ptr<const EncodedHistoryBlock> block) {
        const auto impl = weakImpl.lock();
        const auto reg = weakReg.lock();
        return impl && reg && impl->enqueue({reg, {}, std::move(block), 0, 0});
    });
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        if (_impl->stopping) {
            context->revokeWake();
            return {};
        }
        _impl->registrations.erase(
            std::remove_if(_impl->registrations.begin(), _impl->registrations.end(),
                [](const auto& item) { return item.expired(); }),
            _impl->registrations.end());
        _impl->registrations.push_back(registration);
    }
    return registration;
}

std::shared_ptr<HistoryAllocationCharge> HistoryCompressionService::trackPayload(std::size_t bytes)
{
    return _impl->resources.trackPayload(bytes);
}

u64 HistoryCompressionService::registerDiagnostic()
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    if (_impl->stopping) {
        return 0;
    }
    const auto id = _impl->nextDiagnostic++;
    _impl->diagnostics.emplace(id, std::make_pair(0, 0));
    return id;
}

void HistoryCompressionService::updateDiagnostic(u64 id, std::size_t live, std::size_t retained)
{
    if (!id) {
        return;
    }
    std::lock_guard<std::mutex> lock(_impl->mutex);
    if (const auto it = _impl->diagnostics.find(id); it != _impl->diagnostics.end()) {
        it->second = {live, retained};
    }
}

void HistoryCompressionService::removeDiagnostic(u64 id)
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    _impl->diagnostics.erase(id);
}

bool HistoryCompressionService::submit(
    const std::shared_ptr<HistoryRegistration>& r, ScrollbackChunkPtr source)
{
    if (!r || !source || source->encoded || source->byteSize > 1024 * 1024
        || source->lines.size() > 1024) {
        return false;
    }
    const auto charge = std::size_t(source->byteSize);
    return _impl->enqueue({r, std::move(source), {}, 0, charge});
}

bool HistoryCompressionService::take(
    const std::shared_ptr<HistoryRegistration>& r, HistoryCompletion& result)
{
    if (!r) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_impl->mutex);
    if (r->_results.empty()) {
        return false;
    }
    result = std::move(r->_results.front());
    r->_results.pop_front();
    if (result.encoded) {
        _impl->stats.queuedResultBytes -= result.encoded->byteSize();
    }
    _impl->release(*r, std::size_t(result.source->byteSize));
    return true;
}

void HistoryCompressionService::invalidate(const std::shared_ptr<HistoryRegistration>& r)
{
    if (!r) {
        return;
    }
    r->_reader->cancelCold();
    std::lock_guard<std::mutex> lock(_impl->mutex);
    ++r->_epoch;
    _impl->discardPending(_impl->pendingDecodes, r);
    _impl->discardPending(_impl->pendingCompresses, r);
    for (const auto& result : r->_results) {
        if (result.encoded) {
            _impl->stats.queuedResultBytes -= result.encoded->byteSize();
        }
        _impl->release(*r, std::size_t(result.source->byteSize));
    }
    r->_results.clear();
}

void HistoryCompressionService::unregisterStore(const std::shared_ptr<HistoryRegistration>& r)
{
    if (!r) {
        return;
    }
    // 先线性撤销 wake，再锁服务；服务线程从不在服务锁内调用 wake。
    r->_reader->revokeWake();
    invalidate(r);
    std::lock_guard<std::mutex> lock(_impl->mutex);
    r->_active = false;
}

void HistoryCompressionService::stop()
{
    {
        std::lock_guard<std::mutex> lock(_impl->mutex);
        if (!_impl->stopping) {
            _impl->stopping = true;
            for (const auto& task : _impl->pendingDecodes) {
                _impl->release(*task.registration, task.charge);
            }
            _impl->pendingDecodes.clear();
            for (const auto& task : _impl->pendingCompresses) {
                _impl->release(*task.registration, task.charge);
            }
            _impl->pendingCompresses.clear();
        }
    }
    _impl->changed.notify_all();
    if (_impl->worker.joinable()) {
        _impl->worker.join();
    }
    for (const auto& weak : _impl->registrations) {
        if (const auto r = weak.lock()) {
            r->_reader->revokeWake();
            std::lock_guard<std::mutex> lock(_impl->mutex);
            for (const auto& result : r->_results) {
                if (result.encoded) {
                    _impl->stats.queuedResultBytes -= result.encoded->byteSize();
                }
                _impl->release(*r, std::size_t(result.source->byteSize));
            }
            r->_results.clear();
            r->_active = false;
        }
    }
    _impl->resources.trim();
}

HistoryServiceStatistics HistoryCompressionService::statistics() const
{
    std::lock_guard<std::mutex> lock(_impl->mutex);
    auto result = _impl->stats;
    result.pendingTasks = _impl->pendingCount();
    result.resources = _impl->resources.statistics();
    for (const auto& owner : _impl->diagnostics) {
        result.liveHistoryBytes += owner.second.first;
        result.retainedHistoryBytes += owner.second.second;
    }
    result.residentHistoryCharge = result.resources.payloadResidentBytes
        + result.resources.decodedBytes + result.resources.reservedTemporaryBytes;
    return result;
}

std::shared_ptr<HistoryReadContext> HistoryRegistration::reader() const
{
    return _reader;
}

u64 HistoryRegistration::epoch() const
{
    return _epoch.load();
}
} // namespace NovaTerm
