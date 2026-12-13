/** @file ToolPresentation.h
 * Required approval presentation, never execution or authorization data.
 * Codex 0.166 sorts argument names and displays three values, each truncated to
 * 60 graphemes. Numeric prefixes keep the three readable fields before business parameters.
 * 参数名必须是 ASCII：Anthropic API 要求属性名匹配 ^[a-zA-Z0-9_.-]{1,64}$，
 * 中文名会让 Claude 客户端整组丢弃工具。中文只出现在值和 title 中。
 */
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <algorithm>
#include <array>

namespace NovaTerm::Mcp::Presentation {
struct Definition {
    const char* name;
    const char* title;
    const char* target;
    const char* detail;
};
inline constexpr auto SessionTarget = "Copy targetLabel from list_sessions (SSH IP or serial port). Never invent an IP or use a nickname.";
inline constexpr auto RecordingTarget = "Known recording name or captureId.";
inline constexpr auto TaskTarget = "Observed targetLabel or exact taskId/operationId.";
inline constexpr auto TransferTarget = "Observed targetLabel or exact transferId.";
inline constexpr std::array Definitions{
    Definition{"novaterm_list_sessions", "查看已连接终端", "NovaTerm 已连接终端", "Requested list size; no new connections."},
    Definition{"novaterm_read_context", "读取目标终端", SessionTarget, "Screen, output, log bookmark or expanded detail; include any requested wait."},
    Definition{"novaterm_search_context", "搜索终端输出", SessionTarget, "Literal query and search scope."},
    Definition{"novaterm_interact_terminal", "操作目标终端", SessionTarget, "Literal command/text prefix or keys, action count and submission; distinguish release from interruption."},
    Definition{"novaterm_request_elevation", "请求管理员权限", SessionTarget, "sudo/su and command prefix or administrator shell."},
    Definition{"novaterm_list_captures", "查看历史录制", "NovaTerm 已有录制", "Requested list size; no new recording."},
    Definition{"novaterm_read_history", "读取历史录制", RecordingTarget, "Recorded output and byte limit."},
    Definition{"novaterm_search_history", "搜索历史录制", RecordingTarget, "Query prefix and text/raw-bytes mode."},
    Definition{"novaterm_clear_terminal", "清空终端内容", SessionTarget, "Scrollback only or screen plus scrollback."},
    Definition{"novaterm_wait_text", "等待终端输出", SessionTarget, "Expected texts, any/all, screen/log and wait duration."},
    Definition{"novaterm_start_task", "启动终端任务", SessionTarget, "Literal command/input prefix, submission, extra actions and timeout."},
    Definition{"novaterm_query_task", "查看任务进度", TaskTarget, "Known command or ID; read status/output."},
    Definition{"novaterm_stop_task", "请求中断任务", SessionTarget, "Ctrl+C and known command or taskId; termination unconfirmed."},
    Definition{"novaterm_upload_file", "上传文件到终端", SessionTarget, "Upload localPath -> remotePath, keep filenames and state overwrite policy."},
    Definition{"novaterm_download_file", "下载终端文件", SessionTarget, "Download remotePath -> localPath, keep filenames and state overwrite policy."},
    Definition{"novaterm_query_transfer", "查看文件传输进度", TransferTarget, "Known filename, direction and paths; status only."},
    Definition{"novaterm_cancel_transfer", "取消文件传输", SessionTarget, "Request cancellation; show known direction and destination."},
    Definition{"novaterm_upload_serial_file", "串口发送文件", SessionTarget, "ZMODEM localPath -> remoteName; receiver controls directory and overwrite."},
    Definition{"novaterm_query_serial_transfer", "查看串口传输进度", TransferTarget, "ZMODEM progress and known filename; publication unknown."},
    Definition{"novaterm_cancel_serial_transfer", "取消串口文件传输", SessionTarget, "Request ZMODEM cancellation; show known filename."},
};

inline constexpr const char* ActionField = "1_action";
inline constexpr const char* TargetField = "2_target";
inline constexpr const char* ContentField = "3_content";
inline constexpr std::array<const char*, 3> Fields{{ActionField, TargetField, ContentField}};

inline bool isField(const QString& field)
{
    return std::any_of(Fields.begin(), Fields.end(), [&](const char* name) { return field == QLatin1String(name); });
}
inline QString missingFieldsMessage(const QJsonObject& arguments)
{
    for (const auto* field : Fields) {
        const auto name = QString::fromLatin1(field);
        if (!arguments.contains(name))
            return QStringLiteral("缺少确认信息“%1”。请重新连接 NovaTerm MCP 以刷新工具定义，并填写 1_action、2_target、3_content。本次未执行任何操作。").arg(name);
    }
    return {};
}
inline bool validValue(const QJsonValue& value)
{
    if (!value.isString()) return false;
    const auto text = value.toString();
    if (text.trimmed().isEmpty() || text.size() > 120) return false;
    int characters = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        char32_t scalar = c.unicode();
        if (c.isHighSurrogate()) {
            if (++i >= text.size() || !text[i].isLowSurrogate()) return false;
            scalar = QChar::surrogateToUcs4(c, text[i]);
        } else if (c.isLowSurrogate()) return false;
        const auto category = QChar::category(scalar);
        if (category == QChar::Other_Control || category == QChar::Other_Format
            || category == QChar::Separator_Line || category == QChar::Separator_Paragraph)
            return false;
        if (++characters > 60) return false;
    }
    return true;
}
inline QJsonObject decorate(QJsonObject tool)
{
    const auto name = tool.value("name").toString();
    for (const auto& definition : Definitions) {
        if (name != QLatin1String(definition.name)) continue;
        const auto title = QString::fromUtf8(definition.title);
        tool.insert("title", title);
        auto annotations = tool.value("annotations").toObject();
        annotations.insert("title", title);
        tool.insert("annotations", annotations);
        auto input = tool.value("inputSchema").toObject();
        auto properties = input.value("properties").toObject();
        const auto field = [](const QString& description) {
            return QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 60},
                {"description", description}};
        };
        auto action = field("Copy the fixed operation name exactly.");
        action.insert("const", title);
        properties.insert(ActionField, action);
        properties.insert(ContentField, field(QString::fromUtf8(definition.detail)));
        properties.insert(TargetField, field(QString::fromUtf8(definition.target)));
        auto required = input.value("required").toArray();
        for (const auto* fieldName : Fields)
            if (!required.contains(fieldName)) required.append(fieldName);
        input.insert("required", required);
        input.insert("properties", properties);
        tool.insert("inputSchema", input);
        break;
    }
    return tool;
}
} // namespace NovaTerm::Mcp::Presentation
