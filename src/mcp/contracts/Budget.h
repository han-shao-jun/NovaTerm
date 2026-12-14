/**
 * @file Budget.h
 * @brief MCP 接入、观察、执行与报文预算的唯一取值处。
 *
 * 数值来自 2026-10-18 重构设计 §10 的兼容预算表；迁移期间旧常量
 * `McpProtocol.h` 仍以别名引用这里，禁止在新代码中重复字面量。
 */
#pragma once

#include <QtGlobal>

#include <chrono>

namespace NovaTerm::Mcp::Budget {
inline constexpr int MaxFileRootPathBytes = 1024;
inline constexpr quint64 MaxLocalTransferFileBytes = 64 * 1024 * 1024;
inline constexpr qsizetype LocalTransferChunkBytes = 64 * 1024;
inline constexpr int MaxLocalTransferPathParts = 32;
inline constexpr int MaxFileTransfersPerClient = 16;
inline constexpr int MaxFileTransfers = 64;
inline constexpr int MaxActiveFileTransfers = 2;
inline constexpr std::chrono::milliseconds FileTransferRetention{600000};
inline constexpr std::chrono::milliseconds FileUploadTimeout{120000};
inline constexpr std::chrono::milliseconds FileUploadStallTimeout{15000};
inline constexpr std::chrono::milliseconds FileUploadPublicationTimeout{2000};
inline constexpr std::chrono::milliseconds SerialFileUploadMinTimeout{120000};
inline constexpr std::chrono::milliseconds SerialFileUploadBaseTimeout{60000};
inline constexpr std::chrono::milliseconds SerialFileUploadMaxTimeout{3600000};
inline constexpr quint64 SerialFileUploadBitsPerByte = 32;

// --- 接入与请求调度 -------------------------------------------------------
inline constexpr int MaxClients = 16;
inline constexpr int MaxActiveRequests = 8;
inline constexpr int MaxQueuedRequests = 10;
inline constexpr int MaxWireCalls = MaxActiveRequests + MaxQueuedRequests;
// HTTP/1.1 的每个在途 SSE 响应占一条连接，再留一条连接返回超额响应。
inline constexpr int MaxHttpSockets = MaxWireCalls + 1;
inline constexpr int MaxOperationWaiters = 6;
inline constexpr std::chrono::milliseconds HistorySearchTimeout{12000};
inline constexpr int MaxClearRecordsPerClient = 32;
inline constexpr int MaxClearRecords = 128;
inline constexpr std::chrono::milliseconds ClearRecordRetention{600000};
inline constexpr int MaxTerminalTasksPerClient = 32;
inline constexpr int MaxTerminalTasks = 128;
inline constexpr std::chrono::milliseconds TerminalTaskRetention{600000};
inline constexpr int MaxTerminalInputRecordsPerScope = 4096;
inline constexpr int MaxTerminalInputRecords = 16384;
inline constexpr std::chrono::milliseconds TerminalInputRecordRetention{600000};
inline constexpr std::chrono::milliseconds TerminalTaskDefaultTimeout{600000};
inline constexpr std::chrono::milliseconds TerminalTaskMaxTimeout{3600000};
inline constexpr int MaxTextWaitCandidates = 8;
inline constexpr int MaxTextWaitCandidateBytes = 256;
inline constexpr int DefaultTextWaitScanBytes = 262144;
inline constexpr int MaxTextWaitScanBytes = 1048576;
inline constexpr int MaxTextWaitStatesPerClient = 8;
inline constexpr int MaxTextWaitStates = 32;
inline constexpr std::chrono::milliseconds TextWaitStateLifetime{600000};

// --- 观察与 capture -------------------------------------------------------
inline constexpr std::chrono::milliseconds SnapshotCoalesceInterval{250};
inline constexpr std::chrono::milliseconds SnapshotReadinessBudget{100};
inline constexpr std::chrono::milliseconds SnapshotRetryInterval{10};
inline constexpr int MaxCapturesPerConnection = 4;
inline constexpr int MaxCapturesPerClient = 4;
inline constexpr int MaxCapturesGlobal = 32;
inline constexpr std::chrono::milliseconds CaptureLifetime{60000};
inline constexpr int MaxObservationWaiters = 32;
inline constexpr int MaxAttentionHints = 4;
inline constexpr int MaxObservedControlSessions = 32;
inline constexpr std::chrono::milliseconds ControlIdleRenewal{60000};
inline constexpr qsizetype MaxTextBytes = 256 * 1024;
inline constexpr int MaxFullLines = 1024;
inline constexpr int CompactPayloadBytes = 4 * 1024;
inline constexpr int CompactLines = 24;
inline constexpr int CompactFinalPayloadBytes = 8 * 1024;
inline constexpr int ObservationDefaultPayloadBytes = 65536;
inline constexpr int ObservationDefaultLines = 256;

// --- 单次请求期限 ---------------------------------------------------------
// 业务期限由 `protocol/ToolDeadline.h` 统一推导；wire 侧在业务期限上再加
// `WireDeadlineMargin` 作为交付余量。两处不得各自维护字面量。
inline constexpr std::chrono::milliseconds DefaultToolTimeout{2000};
inline constexpr std::chrono::milliseconds ClearTerminalTimeout{5000};
inline constexpr std::chrono::milliseconds TerminalTaskTimeout{5000};
/** @brief 非 command 动作的交互缺省等待；command 缺省用 MaxTerminalWaitMs。 */
inline constexpr std::chrono::milliseconds InteractDefaultWait{1000};

// --- 终端动作 -------------------------------------------------------------
inline constexpr int MaxTerminalActions = 64;
inline constexpr qsizetype MaxTerminalActionTextBytes = 16 * 1024;
inline constexpr int MaxTerminalWaitMs = 30000;
// Input admission may be delayed by the client or an approval prompt; this is
// independent of the maximum duration of a single observation wait.
inline constexpr std::chrono::milliseconds TerminalInputTokenLifetime{120000};
inline constexpr qsizetype MaxEncodedActionBytes = 64 * 1024;
inline constexpr std::chrono::milliseconds CancelCompletionGrace{250};

// --- 报文 ----------------------------------------------------------------
inline constexpr qsizetype MaxFrameBytes = 2 * 1024 * 1024;
inline constexpr qsizetype MaxOutputQueueBytes = 4 * 1024 * 1024;
/** @brief 保持现行 HTTP/JSON-RPC 请求上限，独立于已经删除的脚本发布能力。 */
inline constexpr qsizetype MaxRequestBytes = 12 * 1024 * 1024 + 256 * 1024;
inline constexpr std::chrono::milliseconds WireDeadlineMargin{5000};

} // namespace NovaTerm::Mcp::Budget
