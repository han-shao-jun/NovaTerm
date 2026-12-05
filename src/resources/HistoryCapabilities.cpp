#include "HistoryCapabilities.h"

namespace NovaTerm::Resources {
namespace {
Recording::ResourceContext context(const Capabilities::InvocationLease& lease,
                                   const ResourceSharingService& resources)
{
    return resources.context(lease.context().principal.value());
}

bool matches(const Capabilities::InvocationLease& lease, Recording::HistoryCaptureId id)
{
    const auto* binding = std::get_if<Capabilities::HistoryCaptureBinding>(&lease.context().resource);
    return binding && binding->id.value() == id.text();
}

template<class Request>
void bindCancellation(Request& request, Capabilities::InvocationLease& lease)
{
    if (!request.cancelled)
        request.cancelled = std::make_shared<std::atomic<bool>>(false);
    lease.onCancel([cancelled = request.cancelled] { cancelled->store(true); });
    request.admitted = [validate = lease.validation(), restriction = std::move(request.admitted)] {
        return !validate() && (!restriction || restriction());
    };
}

template<class Response>
void deliverGuarded(const std::function<std::optional<Capabilities::Rejection>()>& finish,
                    const std::function<void(Capabilities::Result<Response>)>& done,
                    Capabilities::Result<Response> value)
{
    const auto reason = finish();
    if (reason == Capabilities::Rejection::AlreadyCompleted)
        return;
    if (reason)
        done(*reason);
    else
        done(std::move(value));
}
} // namespace

HistoryCapabilities::HistoryCapabilities(Capabilities::CapabilityDispatcher& dispatcher,
                                         ResourceSharingService& resources)
    : _dispatcher(dispatcher), _resources(resources)
{}

void HistoryCapabilities::list(const CaptureListQuery& query,
                               const Capabilities::InvocationContext& invocation,
                               std::function<void(Capabilities::Result<CaptureListPage>)> done) const
{
    auto admitted = _dispatcher.admit(Capabilities::CapabilityId{"history.capture.list"}, invocation);
    if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted)) {
        done(*reason);
        return;
    }
    const auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
    const auto finish = lease.completion();
    deliverGuarded(finish, done, Capabilities::Result<CaptureListPage>{_resources.list(context(lease, _resources), query)});
}

void HistoryCapabilities::read(Recording::HistoryReadRequest request,
                               const Capabilities::InvocationContext& invocation,
                               std::function<void(Capabilities::Result<Recording::HistoryReadPage>)> done) const
{
    auto admitted = _dispatcher.admit(Capabilities::CapabilityId{"history.raw.read"}, invocation);
    if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted)) {
        done(*reason);
        return;
    }
    auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
    auto finish = lease.completion();
    if (!matches(lease, request.captureId)) {
        deliverGuarded(finish, done, Capabilities::Result<Recording::HistoryReadPage>{Capabilities::Rejection::ResourceMismatch});
        return;
    }
    bindCancellation(request, lease);
    const auto resourceContext = context(lease, _resources);
    _resources.readAsync(std::move(request), resourceContext,
        [finish = std::move(finish), done = std::move(done)](Recording::HistoryReadPage page) mutable {
            deliverGuarded(finish, done, Capabilities::Result<Recording::HistoryReadPage>{std::move(page)});
        });
}

void HistoryCapabilities::search(Recording::HistorySearchRequest request,
                                 const Capabilities::InvocationContext& invocation,
                                 std::function<void(Capabilities::Result<EvidenceSearchPage>)> done) const
{
    auto admitted = _dispatcher.admit(Capabilities::CapabilityId{"history.literal.search"}, invocation);
    if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted)) {
        done(*reason);
        return;
    }
    auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
    auto finish = lease.completion();
    if (!matches(lease, request.captureId)) {
        deliverGuarded(finish, done, Capabilities::Result<EvidenceSearchPage>{Capabilities::Rejection::ResourceMismatch});
        return;
    }
    bindCancellation(request, lease);
    const auto resourceContext = context(lease, _resources);
    _resources.searchAsync(std::move(request), resourceContext,
        [finish = std::move(finish), done = std::move(done)](EvidenceSearchPage page) mutable {
            deliverGuarded(finish, done, Capabilities::Result<EvidenceSearchPage>{std::move(page)});
        });
}
}
