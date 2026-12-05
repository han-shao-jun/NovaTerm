#pragma once
#include "ResourceSharingService.h"
#include "capabilities/CapabilityDispatcher.h"
#include <functional>

namespace NovaTerm::Resources {
// 历史目录/原文读取/离线搜索的统一能力准入边界。
class HistoryCapabilities final {
public:
    HistoryCapabilities(Capabilities::CapabilityDispatcher&, ResourceSharingService&);

    void list(const CaptureListQuery& query,
              const Capabilities::InvocationContext& invocation,
              std::function<void(Capabilities::Result<CaptureListPage>)> done) const;
    void read(Recording::HistoryReadRequest request,
              const Capabilities::InvocationContext& invocation,
              std::function<void(Capabilities::Result<Recording::HistoryReadPage>)> done) const;
    void search(Recording::HistorySearchRequest request,
                const Capabilities::InvocationContext& invocation,
                std::function<void(Capabilities::Result<EvidenceSearchPage>)> done) const;

private:
    Capabilities::CapabilityDispatcher& _dispatcher;
    ResourceSharingService& _resources;
};
}
