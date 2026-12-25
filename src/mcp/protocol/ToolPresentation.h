/** @file ToolPresentation.h
 * Required approval presentation, never execution or authorization data.
 * Codex 0.166 sorts argument names and displays three values, each truncated to
 * 60 graphemes. Letter+digit prefixes (a1_/a2_/a3_) keep the three readable
 * fields before all business parameters (earliest is "actions") while staying
 * valid JS/TS/Gemini/Anthropic identifiers so clients never quote or drop them.
 * 接口参数名、固定 const 值、title、描述与错误提示均使用英文。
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
    Definition{"novaterm_list_sessions", "List connected terminals", "NovaTerm connected terminals", "Requested list size; no new connections."},
    Definition{"novaterm_read_context", "Read target terminal", SessionTarget, "Screen, output, log bookmark or expanded detail; include any requested wait."},
    Definition{"novaterm_search_context", "Search terminal output", SessionTarget, "Literal query and search scope."},
    Definition{"novaterm_interact_terminal", "Interact with terminal", SessionTarget, "Literal command/text prefix or keys, action count and submission; distinguish release from interruption."},
    Definition{"novaterm_request_elevation", "Request elevated access", SessionTarget, "sudo/su and command prefix or administrator shell."},
    Definition{"novaterm_list_captures", "List saved recordings", "NovaTerm saved recordings", "Requested list size; no new recording."},
    Definition{"novaterm_read_history", "Read saved recording", RecordingTarget, "Recorded output and byte limit."},
    Definition{"novaterm_search_history", "Search saved recording", RecordingTarget, "Query prefix and text/raw-bytes mode."},
    Definition{"novaterm_clear_terminal", "Clear terminal buffer", SessionTarget, "Scrollback only or screen plus scrollback."},
    Definition{"novaterm_wait_text", "Wait for terminal output", SessionTarget, "Expected texts, any/all, screen/log and wait duration."},
    Definition{"novaterm_start_task", "Start terminal task", SessionTarget, "Literal command/input prefix, submission, extra actions and timeout."},
    Definition{"novaterm_query_task", "Query task progress", TaskTarget, "Known command or ID; read status/output."},
    Definition{"novaterm_stop_task", "Request task interrupt", SessionTarget, "Ctrl+C and known command or taskId; termination unconfirmed."},
    Definition{"novaterm_upload_file", "Upload file to terminal", SessionTarget, "Upload localPath -> remotePath, keep filenames and state overwrite policy."},
    Definition{"novaterm_download_file", "Download file from terminal", SessionTarget, "Download remotePath -> localPath, keep filenames and state overwrite policy."},
    Definition{"novaterm_query_transfer", "Query file transfer", TransferTarget, "Known filename, direction and paths; status only."},
    Definition{"novaterm_cancel_transfer", "Cancel file transfer", SessionTarget, "Request cancellation; show known direction and destination."},
    Definition{"novaterm_upload_serial_file", "Send file over serial", SessionTarget, "ZMODEM localPath -> remoteName; receiver controls directory and overwrite."},
    Definition{"novaterm_query_serial_transfer", "Query serial transfer", TransferTarget, "ZMODEM progress and known filename; publication unknown."},
    Definition{"novaterm_cancel_serial_transfer", "Cancel serial transfer", SessionTarget, "Request ZMODEM cancellation; show known filename."},
};

inline constexpr const char* ActionField = "a1_action";
inline constexpr const char* TargetField = "a2_target";
inline constexpr const char* ContentField = "a3_content";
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
            return QStringLiteral("Missing display field \"%1\". Reconnect NovaTerm MCP to refresh tool definitions and provide a1_action, a2_target, and a3_content. No action was performed.").arg(name);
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
