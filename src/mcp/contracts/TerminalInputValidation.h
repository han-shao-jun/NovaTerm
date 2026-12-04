#pragma once
#include "ToolRequests.h"
namespace NovaTerm::Mcp {
// Payload invariants shared by wire and typed local entrypoints; empty means valid.
QString validateTerminalActions(const std::vector<TerminalAction>& actions);
// 宽松准入只接受一次新命令提交，包含单行文本与一个行结束动作。
QString validateRelaxedTerminalActions(const std::vector<TerminalAction>& actions, bool replying);
}
