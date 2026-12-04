#pragma once
#include "mcp/contracts/ToolRequests.h"
#include "capabilities/CapabilityTypes.h"

namespace NovaTerm::Mcp {
/** @brief 将终端工具请求映射到对应的能力 ID（仅涵盖核心终端工具集）。 */
inline Capabilities::CapabilityId terminalCapability(const ToolRequest& request)
{
    if (std::holds_alternative<ListSessionsRequest>(request)) {
        return Capabilities::CapabilityId{QStringLiteral("session.list")};
    }
    if (std::holds_alternative<ReadContextRequest>(request)) {
        return Capabilities::CapabilityId{QStringLiteral("terminal.context.read")};
    }
    if (std::holds_alternative<SearchContextRequest>(request)) {
        return Capabilities::CapabilityId{QStringLiteral("terminal.context.search")};
    }
    if (std::holds_alternative<InteractTerminalRequest>(request)) {
        return Capabilities::CapabilityId{QStringLiteral("terminal.interact")};
    }
    return Capabilities::CapabilityId{QStringLiteral("terminal.elevation.request")};
}
} // namespace NovaTerm::Mcp
