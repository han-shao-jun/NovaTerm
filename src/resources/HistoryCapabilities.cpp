#include "HistoryCapabilities.h"

#include <atomic>
#include <memory>
#include <utility>

namespace NovaTerm::Resources {
namespace {

Recording::ResourceContext resourceContext(const Capabilities::InvocationLease& lease,
                                           const ResourceSharingService& resources)
{
    return resources.context(lease.context().principal.value());
}

bool matchesCapture(const Capabilities::InvocationLease& lease, Recording::HistoryCaptureId id)
{
    const auto* binding = std::get_if<Capabilities::HistoryCaptureBinding>(
        &lease.context().resource);
    return binding && binding->id.value() == id.text();
}

template <class Request>
void bindCancellation(Request& request, Capabilities::InvocationLease& lease)
{
    if (!request.cancelled)
        request.cancelled = std::make_shared<std::atomic<bool>>(false);
    lease.onCancel([cancelled = request.cancelled] { cancelled->store(true); });
    request.admitted = [validate = lease.validation(),
                        restriction = std::move(request.admitted)] {
        return !validate() && (!restriction || restriction());
    };
}

} // namespace

HistoryCapabilities::HistoryCapabilities(Capabilities::CapabilityDispatcher& dispatcher,
                                         ResourceSharingService& resources)
    : _dispatcher(dispatcher)
    , _resources(resources)
{
}

Capabilities::Result<CaptureListPage> HistoryCapabilities::list(
    CaptureListQuery query, const Capabilities::InvocationContext& context) const
{
    auto admitted = _dispatcher.admit(
        Capabilities::CapabilityId{QStringLiteral("history.capture.list")}, context);
    if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted))
        return *reason;

    auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
    auto page = _resources.list(resourceContext(lease, _resources), query);
    if (const auto reason = lease.complete())
        return *reason;
    return page;
}

void HistoryCapabilities::readAsync(
    Recording::HistoryReadRequest request,
    const Capabilities::InvocationContext& context,
    std::function<void(Capabilities::Result<Recording::HistoryReadPage>)> done) const
{
    auto admitted = _dispatcher.admit(
        Capabilities::CapabilityId{QStringLiteral("history.raw.read")}, context);
    if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted)) {
        done(*reason);
        return;
    }

    auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
    if (!matchesCapture(lease, request.captureId)) {
        done(Capabilities::Rejection::ResourceMismatch);
        return;
    }

    bindCancellation(request, lease);
    auto finish = lease.completion();
    auto resourceCtx = resourceContext(lease, _resources);
    _resources.readAsync(
        std::move(request), std::move(resourceCtx),
        [finish = std::move(finish), done = std::move(done)](Recording::HistoryReadPage page) {
            const auto reason = finish();
            if (reason == Capabilities::Rejection::AlreadyCompleted)
                return;
            if (reason)
                done(*reason);
            else
                done(std::move(page));
        });
}

void HistoryCapabilities::searchAsync(
    Recording::HistorySearchRequest request,
    const Capabilities::InvocationContext& context,
    std::function<void(Capabilities::Result<EvidenceSearchPage>)> done) const
{
    auto admitted = _dispatcher.admit(
        Capabilities::CapabilityId{QStringLiteral("history.literal.search")}, context);
    if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted)) {
        done(*reason);
        return;
    }

    auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
    if (!matchesCapture(lease, request.captureId)) {
        done(Capabilities::Rejection::ResourceMismatch);
        return;
    }

    bindCancellation(request, lease);
    auto finish = lease.completion();
    auto resourceCtx = resourceContext(lease, _resources);
    _resources.searchAsync(
        std::move(request), std::move(resourceCtx),
        [finish = std::move(finish), done = std::move(done)](EvidenceSearchPage page) {
            const auto reason = finish();
            if (reason == Capabilities::Rejection::AlreadyCompleted)
                return;
            if (reason)
                done(*reason);
            else
                done(std::move(page));
        });
}

} // namespace NovaTerm::Resources
