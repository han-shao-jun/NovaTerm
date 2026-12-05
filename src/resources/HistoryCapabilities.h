#pragma once

#include "ResourceSharingService.h"
#include "capabilities/CapabilityDispatcher.h"

#include <functional>

namespace NovaTerm::Resources {

/**
 * @brief 历史捕获域的能力准入入口，直接经 CapabilityDispatcher 校验授权与取消。
 */
class HistoryCapabilities final
{
public:
    HistoryCapabilities(Capabilities::CapabilityDispatcher& dispatcher,
                        ResourceSharingService& resources);

    [[nodiscard]] Capabilities::Result<CaptureListPage> list(
        CaptureListQuery query,
        const Capabilities::InvocationContext& context) const;

    void readAsync(
        Recording::HistoryReadRequest request,
        const Capabilities::InvocationContext& context,
        std::function<void(Capabilities::Result<Recording::HistoryReadPage>)> done) const;

    void searchAsync(
        Recording::HistorySearchRequest request,
        const Capabilities::InvocationContext& context,
        std::function<void(Capabilities::Result<EvidenceSearchPage>)> done) const;

private:
    Capabilities::CapabilityDispatcher& _dispatcher;
    ResourceSharingService& _resources;
};

} // namespace NovaTerm::Resources
