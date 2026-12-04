/**
 * @file ToolDeadline.h
 * @brief 单次工具请求的业务期限与 wire 期限；wire 侧与执行侧共用这一张表。
 *
 * 业务期限是执行侧的收口时刻：到点由服务端取消后端并返回业务错误。
 * wire 期限是外层安全网，必须不早于业务期限，否则会在业务收口前取消后端工作
 * （`search_history` 曾因此在默认 2 秒提前取消正常分页）。
 * 等待类工具的业务期限已含一次 `WireDeadlineMargin` 交付宽限，wire 不再叠加。
 */
#pragma once

#include "ToolCall.h"
#include "mcp/contracts/Budget.h"

#include <chrono>
#include <optional>
#include <type_traits>
#include <variant>

namespace NovaTerm::Mcp {

/** @brief 单个请求的两条截止时刻；`wire` 始终不早于 `business`。 */
struct ToolDeadline
{
    std::chrono::milliseconds business{Budget::DefaultToolTimeout};
    std::chrono::milliseconds wire{Budget::DefaultToolTimeout};
};

namespace DeadlineDetail {

inline std::chrono::milliseconds waitOf(std::optional<std::chrono::milliseconds> wait,
                                        std::chrono::milliseconds fallback)
{
    return wait.value_or(fallback);
}

/** @brief 首个动作决定交互的缺省等待：release 不等待，command 留足观测预算。 */
inline std::chrono::milliseconds interactWait(const InteractTerminalRequest& request)
{
    const auto command = request.actions.empty()
        || std::holds_alternative<CommandAction>(request.actions.front());
    const auto fallback = command ? std::chrono::milliseconds{Budget::MaxTerminalWaitMs}
                                  : Budget::InteractDefaultWait;
    return waitOf(request.wait, fallback);
}

inline bool releasesFirst(const InteractTerminalRequest& request)
{
    return !request.actions.empty()
        && std::holds_alternative<ReleaseAction>(request.actions.front());
}

} // namespace DeadlineDetail

/**
 * @brief 按已解码的请求推导期限。
 *
 * 新增工具必须在这里登记；不要在执行侧或 wire 侧另写字面量。
 */
[[nodiscard]] inline ToolDeadline toolDeadline(const ToolCall& call)
{
    using std::chrono::milliseconds;
    const auto quick = ToolDeadline{Budget::DefaultToolTimeout, Budget::DefaultToolTimeout};
    const auto withMargin = [](milliseconds business) {
        return ToolDeadline{business, business + Budget::WireDeadlineMargin};
    };
    // 等待类工具：业务期限已含交付宽限，wire 与业务期限相同。
    const auto waiting = [](milliseconds wait) {
        const auto total = wait + Budget::WireDeadlineMargin;
        return ToolDeadline{total, total};
    };

    if (const auto* tool = std::get_if<ToolRequest>(&call)) {
        if (const auto* read = std::get_if<ReadContextRequest>(tool)) {
            if (read->wait) {
                return waiting(*read->wait);
            }
            // 无等待的 compact 读取仍要留足一次性投影的交付时间。
            return read->projection == ProjectionMode::Compact
                ? withMargin(Budget::DefaultToolTimeout)
                : quick;
        }
        if (const auto* interact = std::get_if<InteractTerminalRequest>(tool)) {
            return DeadlineDetail::releasesFirst(*interact)
                ? quick
                : waiting(DeadlineDetail::interactWait(*interact));
        }
        if (const auto* elevation = std::get_if<RequestElevationRequest>(tool)) {
            return waiting(DeadlineDetail::waitOf(
                elevation->wait, milliseconds{Budget::MaxTerminalWaitMs}));
        }
        return quick;
    }
    if (const auto* history = std::get_if<HistoryToolRequest>(&call)) {
        if (std::holds_alternative<SearchHistoryRequest>(*history)) {
            return withMargin(Budget::HistorySearchTimeout);
        }
        return quick;
    }
    if (std::holds_alternative<ClearRequest>(call)) {
        return withMargin(Budget::ClearTerminalTimeout);
    }
    if (const auto* waitText = std::get_if<WaitTextRequest>(&call)) {
        return waiting(waitText->wait);
    }
    if (std::holds_alternative<TerminalTaskRequest>(call)) {
        return withMargin(Budget::TerminalTaskTimeout);
    }
    // 文件传输只受理并返回 transferId，进度与结果由查询读取。
    return quick;
}

} // namespace NovaTerm::Mcp
