#pragma once
#include "ToolRequests.h"

class QDataStream;

namespace NovaTerm::Mcp {
// Payload invariants shared by wire and typed local entrypoints; empty means valid.
QString validateTerminalActions(const std::vector<TerminalAction>& actions);
// 宽松准入只接受一次新命令提交，包含单行文本与一个行结束动作。
QString validateRelaxedTerminalActions(const std::vector<TerminalAction>& actions, bool replying);
// 将动作序列确定性写入数据流，供输入重放与任务身份哈希共用。
void appendTerminalActionsForHash(QDataStream& stream, const std::vector<TerminalAction>& actions);
}
