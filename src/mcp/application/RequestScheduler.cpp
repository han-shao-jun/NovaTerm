/** @file RequestScheduler.cpp @brief 每 peer 请求预算与交付队列实现。 */
#include "RequestScheduler.h"

#include <algorithm>
#include <utility>

namespace NovaTerm::Mcp {

RequestScheduler::RequestScheduler(RequestSchedulerLimits limits) : _limits(limits) {}

RequestScheduler::Peer* RequestScheduler::findPeer(const QString& peer)
{
    const auto found = _peers.find(peer);
    return found == _peers.end() ? nullptr : &found.value();
}

const RequestScheduler::Peer* RequestScheduler::findPeer(const QString& peer) const
{
    const auto found = _peers.constFind(peer);
    return found == _peers.cend() ? nullptr : &found.value();
}

RequestScheduler::Admission RequestScheduler::enqueue(const QString& peer,
    const QString& request, std::function<void()> run)
{
    if (queueFull(peer)) {
        return Admission::QueueFull;
    }
    _peers[peer].queued.push_back(Entry{request, std::move(run), false});
    return Admission::Accepted;
}

std::vector<RequestScheduler::Delivery> RequestScheduler::takeReady()
{
    std::vector<Delivery> deliveries;
    for (auto it = _peers.begin(); it != _peers.end(); ++it) {
        auto& state = it.value();
        while (state.active < _limits.maxActive && !state.queued.empty()) {
            auto entry = std::move(state.queued.front());
            state.queued.pop_front();
            if (entry.cancelled) {
                continue;
            }
            ++state.active;
            state.activeRequests.insert(entry.request);
            deliveries.push_back(Delivery{it.key(), entry.request, std::move(entry.run)});
        }
    }
    return deliveries;
}

bool RequestScheduler::hasReady() const
{
    for (auto it = _peers.cbegin(); it != _peers.cend(); ++it) {
        if (it.value().active < _limits.maxActive && !it.value().queued.empty()) {
            return true;
        }
    }
    return false;
}

void RequestScheduler::complete(const QString& peer, const QString& request)
{
    auto* state = findPeer(peer);
    if (!state) {
        return;
    }
    if (state->activeRequests.remove(request)) {
        if (state->active > 0) {
            --state->active;
        }
    }
    // 未投递就结束（取消/提前拒绝）的请求不再占用队列。
    for (auto it = state->queued.begin(); it != state->queued.end(); ++it) {
        if (it->request == request) {
            state->queued.erase(it);
            break;
        }
    }
}

void RequestScheduler::cancel(const QString& peer, const QString& request)
{
    auto* state = findPeer(peer);
    if (!state) {
        return;
    }
    if (state->activeRequests.contains(request)) {
        return; // 已投递：由执行方 complete() 结束；取消语义由任务自身承载。
    }
    for (auto& entry : state->queued) {
        if (entry.request == request) {
            entry.cancelled = true;
            return;
        }
    }
}

void RequestScheduler::removePeer(const QString& peer)
{
    _peers.remove(peer);
}

int RequestScheduler::activeCount(const QString& peer) const
{
    const auto* state = findPeer(peer);
    return state ? state->active : 0;
}

int RequestScheduler::queuedCount(const QString& peer) const
{
    const auto* state = findPeer(peer);
    // 等待下次投递的队首请求可先占用空闲的活动名额。
    return state ? (std::max)(0, state->active + int(state->queued.size()) - _limits.maxActive) : 0;
}

bool RequestScheduler::queueFull(const QString& peer) const
{
    const auto* state = findPeer(peer);
    const int pending = state ? state->active + int(state->queued.size()) : 0;
    return pending >= _limits.maxActive + _limits.maxQueued;
}

std::size_t RequestScheduler::peerCount() const { return static_cast<std::size_t>(_peers.size()); }

bool RequestScheduler::contains(const QString& peer, const QString& request) const
{
    const auto* state = findPeer(peer);
    if (!state) {
        return false;
    }
    if (state->activeRequests.contains(request)) {
        return true;
    }
    for (const auto& entry : state->queued) {
        if (entry.request == request) {
            return true;
        }
    }
    return false;
}

void RequestScheduler::clear() { _peers.clear(); }

} // namespace NovaTerm::Mcp
