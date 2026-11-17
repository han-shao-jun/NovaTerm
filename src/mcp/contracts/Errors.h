/**
 * @file Errors.h
 * @brief MCP 业务错误、可重试提示与 `Result<T>`；错误码到字符串只有一处映射。
 *
 * 正常拒绝（无权限、忙、过期、结果未知）用 `Result` 表达，不使用异常。
 */
#pragma once

#include <QString>

#include <chrono>
#include <optional>
#include <utility>
#include <variant>

namespace NovaTerm::Mcp {

/**
 * @brief 现行工具协议使用的错误码；名称即对外 `error.code` 文本。
 *
 * 新增错误码必须同时在这里登记，编码处只允许使用本枚举，禁止散落字符串。
 * 历史与证据模块自带 `SOURCE_UNAVAILABLE`、`CURSOR_EXPIRED`、`EVIDENCE_EXPIRED`
 * 等文本，由各模块自己持有并以字符串返回；MCP 不再重复登记这些条目，
 * 也不从本表推断存在对应工具。
 */
enum class ErrorCode {
    InvalidArgument,
    Busy,
    DeadlineExceeded,
    McpDisabled,
    AppUnavailable,
    ResponseTooLarge,
    ResponseMetadataLimit,
    SessionNotAvailable,
    SessionNotReady,
    StaleSessionEpoch,
    CursorStale,
    CaptureExpired,
    CaptureNotAvailable,
    ContextNotReady,
    TaskNotAvailable,
    TargetOperationConflict,
    CommandConfirmationStale,
    CommandContextChanged,
    CommandOutcomeUnknown,
    TerminalPermissionRequired,
    TerminalBusy,
    ControlInvalid,
    InputBusy,
    InputAlreadySubmitted,
    InputOutOfOrder,
    InputSequenceConflict,
    InputTokenExpired,
    TextBudgetTooSmall,
    ElevationPermissionRequired,
    ElevationAdapterUnavailable,
    TargetIdentityUnverified,
    FileTransferBusy,
    CredentialUpdateInProgress,
    PermissionDenied,
    Cancelled,
};

/** @brief 错误码对应的对外字符串；唯一映射点。 */
[[nodiscard]] const char* errorCodeName(ErrorCode code);

/** @brief 从对外字符串恢复错误码；未知文本返回 `std::nullopt`。 */
[[nodiscard]] std::optional<ErrorCode> errorCodeFromName(const QString& name);

/**
 * @brief 可重试提示。
 *
 * `retryable` 与 `after` 分开保存：现有协议存在「不可重试但带建议等待」
 * 的历史报文，不能在迁移中改变其外部形状。
 */
struct RetryHint
{
    bool retryable{false};
    std::chrono::milliseconds after{0};
};

/** @brief 业务错误值。 */
struct Error
{
    Error() = default;
    explicit Error(ErrorCode value, QString displayMessage = {})
        : code(value), message(std::move(displayMessage))
    {
    }
    Error(ErrorCode value, QString displayMessage, RetryHint hint)
        : code(value), message(std::move(displayMessage)), retry(hint)
    {
    }

    ErrorCode code{ErrorCode::InvalidArgument};
    QString message; ///< 为空表示使用错误码名称，与历史 `error(code)` 一致。
    std::optional<RetryHint> retry;
};

/**
 * @brief RPC 级权限、身份或资源绑定拒绝的唯一对外错误。
 *
 * 契约要求这类拒绝不暴露未授权目标是否存在及其授权状态，因此统一隐藏为
 * `SESSION_NOT_AVAILABLE`。已被受理的传输在授权失效后终止属于结果事实，
 * 写在该记录自己的 `errorCode` 中，不经过这里。
 */
[[nodiscard]] inline Error accessDenied() { return Error{ErrorCode::SessionNotAvailable}; }

/**
 * @brief C++17 的正常/错误二选一；不引入 `std::expected` 或异常式拒绝。
 *
 * 默认错误类型是协议 `Error`；应用层需要不同拒绝语义（如授权拒绝）时
 * 显式给出 `E`，避免把界面原因硬塞进对外错误码。
 */
template <class T, class E = Error>
using Result = std::variant<T, E>;

template <class T, class E = Error>
[[nodiscard]] bool isError(const Result<T, E>& result)
{
    return std::holds_alternative<E>(result);
}

/** @brief 错误视图；成功时返回空指针。 */
template <class T, class E = Error>
[[nodiscard]] const E* errorIfAny(const Result<T, E>& result)
{
    return std::get_if<E>(&result);
}

} // namespace NovaTerm::Mcp
