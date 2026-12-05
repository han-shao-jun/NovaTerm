/**
 * @file ToolCodec.cpp
 * @brief 现行工具目录、参数校验、强类型解码与错误编码。
 *
 * Schema 与逐字段校验从重构前 `McpProtocol.cpp` 原样迁入；目录 fixture
 * `tests/mcp/fixtures/tool-catalog-2026-10-18.json` 锁定外部兼容性。
 */
#include "ToolPresentation.h"
#include "ToolCodec.h"
#include "HistoryToolCodec.h"
#include "mcp/contracts/TerminalInputValidation.h"
#include "capabilities/terminal/LegacyTerminalMapping.h"
#include "capabilities/CapabilityRegistry.h"
#include "mcp/contracts/Budget.h"
#include "mcp/contracts/FileTransferPaths.h"
#include "mcp/McpProtocol.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <type_traits>
#include <utility>
#include <vector>

namespace NovaTerm::Mcp {
namespace {

QJsonObject stringSchema(int limit = 1024) { return {{"type", "string"}, {"maxLength", limit}}; }
QJsonObject integerSchema(int minimum, int maximum, int fallback)
{
    return {{"type", "integer"}, {"minimum", minimum}, {"maximum", maximum}, {"default", fallback}};
}
QJsonObject schema(const QJsonObject& properties, const QJsonArray& required)
{
    return {{"type", "object"}, {"properties", properties}, {"required", required},
        {"additionalProperties", false}};
}
// 单遍扫描 UTF-16：同时校验 NUL、孤立代理项与精确 UTF-8 字节上界，避免临时 toUtf8() 堆分配。
bool validSchemaString(const QString& text, int minLength, int maxLength)
{
    const qsizetype length = text.size();
    if (length < minLength || length > maxLength)
        return false;
    const QChar* data = text.constData();
    qsizetype utf8Bytes = 0;
    for (qsizetype i = 0; i < length; ++i) {
        const char16_t unit = data[i].unicode();
        if (unit == 0)
            return false;
        if (unit <= 0x7Fu) {
            utf8Bytes += 1;
        } else if (unit <= 0x7FFu) {
            utf8Bytes += 2;
        } else if (QChar::isHighSurrogate(unit)) {
            // Reject lone UTF-16 surrogates instead of silently replacing input during encoding.
            if (++i >= length || !QChar::isLowSurrogate(data[i].unicode()))
                return false;
            utf8Bytes += 4;
        } else if (QChar::isLowSurrogate(unit)) {
            return false;
        } else {
            utf8Bytes += 3;
        }
        if (utf8Bytes > maxLength)
            return false;
    }
    return true;
}

bool validSchemaValue(const QJsonValue& value, const QJsonObject& rule)
{
    if (rule.contains("oneOf")) {
        int matches = 0;
        for (const auto& variant : rule.value("oneOf").toArray())
            matches += validSchemaValue(value, variant.toObject());
        return matches == 1;
    }
    if (rule.contains("const") && value != rule.value("const")) return false;
    if (rule.contains("enum") && !rule.value("enum").toArray().contains(value)) return false;
    const auto type = rule.value("type").toString();
    if (type == "string") {
        if (!value.isString()) return false;
        return validSchemaString(value.toString(),
                                 rule.value("minLength").toInt(),
                                 rule.value("maxLength").toInt(1024));
    }
    if (type == "integer") {
        const auto number = value.toDouble();
        return value.isDouble() && std::isfinite(number) && std::floor(number) == number
            && number >= rule.value("minimum").toDouble()
            && number <= rule.value("maximum").toDouble();
    }
    if (type == "boolean") return value.isBool();
    if (type == "object") {
        if (!value.isObject()) return false;
        const auto object = value.toObject();
        for (const auto& required : rule.value("required").toArray())
            if (!object.contains(required.toString())) return false;
        const auto properties = rule.value("properties").toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (!properties.contains(it.key())) {
                if (!rule.value("additionalProperties").toBool(true)) return false;
            } else if (!validSchemaValue(it.value(), properties.value(it.key()).toObject())) return false;
        }
        return true;
    }
    if (type == "array") {
        if (!value.isArray()) return false;
        const auto array = value.toArray();
        if (array.size() < rule.value("minItems").toInt()
            || array.size() > rule.value("maxItems").toInt(Budget::MaxTerminalActions)) return false;
        for (const auto& item : array)
            if (!validSchemaValue(item, rule.value("items").toObject())) return false;
        if (rule.value("uniqueItems").toBool()) {
            for (qsizetype i = 0; i < array.size(); ++i)
                for (qsizetype j = i + 1; j < array.size(); ++j)
                    if (array[i] == array[j]) return false;
        }
        return true;
    }
    return type.isEmpty();
}
bool hasControlCharacters(const QString& text)
{
    return std::any_of(text.begin(), text.end(), [](QChar c) {
        return c.unicode() < 32 || c.unicode() == 127;
    });
}
std::vector<TerminalAction> terminalActions(const QJsonArray& values);

} // namespace

const QJsonArray& ToolCodec::catalog()
{
    static const QJsonArray catalog = [] {
    const QJsonObject identity{{"sessionId", stringSchema(36)}, {"epoch", stringSchema(64)}};
    const QJsonArray requiredIdentity{"sessionId", "epoch"};
    QJsonObject read = identity;
    read.insert("source", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"observation", "log"}}});
    read.insert("start", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"tail", "oldest"}}});
    read.insert("sinceToken", stringSchema());
    read.insert("includeViewport", QJsonObject{{"type", "boolean"}, {"default", true}});
    read.insert("maxBytes", integerSchema(1, int(Budget::MaxTextBytes), 65536));
    read.insert("maxLines", integerSchema(1, 1024, 256));
    const QJsonObject responseMode{{"type", "string"}, {"enum", QJsonArray{"compact", "full"}}};
    const QJsonObject waitFor{{"type", "string"}, {"enum", QJsonArray{"attention", "completion", "change"}}};
    read.insert("responseMode", responseMode);
    read.insert("waitFor", waitFor);
    read.insert("waitMs", integerSchema(0, Budget::MaxTerminalWaitMs, 0));
    read.insert("expandToken", stringSchema(4096));
    QJsonObject interaction = identity;
    auto inputToken = stringSchema(4096);
    inputToken.insert("minLength", 1);
    inputToken.insert("description", "Optional legacy observation token. Omit for direct admission after client approval. If supplied, it must remain valid; invalid or expired tokens never fall back to direct admission.");
    interaction.insert("inputToken", inputToken);
    const QJsonObject operationId{{"type", "string"}, {"format", "uuid"}, {"minLength", 36}, {"maxLength", 36},
        {"pattern", "^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"},
        {"description", "Generate a new nonzero lowercase UUID without braces for a new operation. Reuse it only for an identical retry or confirmation."}};
    interaction.insert("operationId", operationId);
    interaction.insert("waitMs", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", Budget::MaxTerminalWaitMs}});
    interaction.insert("waitFor", waitFor);
    interaction.insert("responseMode", QJsonObject{{"type", "string"},
        {"enum", QJsonArray{"compact", "full"}}, {"default", "compact"}});
    interaction.insert("replyToExecutionId", stringSchema(64));
    interaction.insert("requireVerifiedReady", QJsonObject{{"type", "boolean"}});
    interaction.insert("relaxedAdmission", QJsonObject{{"type", "boolean"},
        {"description", "After list_sessions reports relaxedPermissions=true, set true for one fresh command or one nonempty text action followed by line_ending. Requires current relaxed permission. Omit for terminal replies and other input."}});
    QJsonArray actionVariants;
    const auto action = [&](const char* kind, QJsonObject fields, QJsonArray required) {
        fields.insert("type", QJsonObject{{"type", "string"}, {"const", kind}, {"maxLength", 16}});
        required.append("type");
        actionVariants.append(schema(fields, required));
    };
    auto actionText = stringSchema(int(Budget::MaxTerminalActionTextBytes));
    actionText.insert("description",
        "Text to type, without CR, LF or other C0/DEL control characters. Add a separate line_ending action to submit a shell command.");
    action("text", {{"text", actionText}}, {"text"});

    auto actionPaste = stringSchema(int(Budget::MaxTerminalActionTextBytes));
    actionPaste.insert("description",
        "Text to send through terminal paste handling. May contain line breaks.");
    action("paste", {{"text", actionPaste}}, {"text"});
    const QJsonObject modifierItem{{"type", "string"}, {"enum", QJsonArray{"Shift", "Alt", "Ctrl"}}};
    const QJsonObject modifiers{{"type", "array"}, {"maxItems", 3},
        {"uniqueItems", true}, {"items", modifierItem}};
    auto actionKey = stringSchema(16);
    actionKey.insert("description",
        "One printable character or a named terminal key such as Enter. For Ctrl+C, use key=c and modifiers=[\"Ctrl\"]; do not put Ctrl+C in key.");
    action("key", {{"key", actionKey}, {"modifiers", modifiers}}, {"key"});
    action("line_ending", {}, {});
    action("command", {{"command", QJsonObject{{"type", "string"}, {"minLength", 1},
        {"maxLength", int(Budget::MaxTerminalActionTextBytes)},
        {"description", "One shell command line without control characters. Use only when canSubmitCommand=true. This action submits the line itself and must be the only action."}}}}, {"command"});
    const auto actionList = [&](bool allowRelease) {
        auto description = QStringLiteral(
            "For a confirmed idle shell prompt with canInteract=true, use "
            "[{\"type\":\"text\",\"text\":\"pwd\"},{\"type\":\"line_ending\"}]. "
            "Use command alone only when canSubmitCommand=true. Total action text is limited to 16 KiB of UTF-8.");
        if (allowRelease)
            description += QStringLiteral(" Use release alone to relinquish input control.");
        return QJsonObject{{"type", "array"}, {"minItems", 1},
            {"maxItems", Budget::MaxTerminalActions}, {"items", QJsonObject{{"oneOf", actionVariants}}},
            {"description", description}};
    };
    const auto taskActions = actionList(false);
    action("release", {}, {});
    interaction.insert("actions", actionList(true));
    QJsonObject elevation = identity;
    elevation.insert("inputToken", interaction.value("inputToken"));
    elevation.insert("operationId", interaction.value("operationId"));
    elevation.insert("method", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"sudo", "su"}}});
    elevation.insert("mode", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"command", "shell"}}});
    elevation.insert("command", QJsonObject{{"type", "string"}, {"minLength", 1},
        {"maxLength", int(Budget::MaxTerminalActionTextBytes)}});
    elevation.insert("waitMs", interaction.value("waitMs"));
    elevation.insert("waitFor", waitFor);
    elevation.insert("responseMode", interaction.value("responseMode"));
    QJsonObject search = identity;
    search.insert("captureId", stringSchema(64));
    search.insert("query", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}});
    search.insert("scope", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"both", "viewport", "recent_output"}}, {"default", "both"}});
    search.insert("caseSensitive", QJsonObject{{"type", "boolean"}, {"default", true}});
    search.insert("maxMatches", integerSchema(1, 100, 20));
    const auto boolean = QJsonObject{{"type", "boolean"}};
    const auto text = QJsonObject{{"type", "string"}};
    const auto nullableText = QJsonObject{{"type", QJsonArray{"string", "null"}}};
    const auto unsignedInteger = QJsonObject{{"type", "integer"}, {"minimum", 0}};
    const auto object = [&](QJsonObject properties) {
        QJsonArray required;
        for (auto it = properties.begin(); it != properties.end(); ++it) required.append(it.key());
        return schema(properties, required);
    };
    const auto array = [](QJsonObject item) { return QJsonObject{{"type", "array"}, {"items", item}}; };
    const auto enumeration = [](QJsonArray values) { return QJsonObject{{"type", "string"}, {"enum", values}}; };
    const auto state = enumeration({"created", "connecting", "running", "reconnecting", "failed", "closing", "closed"});
    const auto transport = enumeration({"local_shell", "ssh", "serial", "telnet", "custom"});
    const auto decimal = QJsonObject{{"type", "string"}, {"pattern", "^[0-9]+$"}};
    const auto resultError = schema({{"code", text}, {"message", text}, {"retryable", boolean},
        {"retryAfterMs", unsignedInteger}}, {"code", "message", "retryable"});
    QHash<QString, QJsonObject> dataSchemas;
    auto sessionItem = object({{"sessionId", text}, {"epoch", text},
        {"state", state}, {"transport", transport}, {"displayName", text}, {"displayNameTruncated", boolean},
        {"capabilities", array(enumeration({"read_context", "search_context", "terminal_interaction", "managed_elevation"}))}});
    auto sessionProperties = sessionItem.value("properties").toObject();
    const auto openObject = QJsonObject{{"type", "object"}, {"additionalProperties", true}};
    sessionProperties.insert("targetLabel", text);
    sessionProperties.insert("sessionState", state);
    sessionProperties.insert("connected", boolean);
    sessionProperties.insert("permissions", openObject);
    sessionProperties.insert("availability", openObject);
    sessionProperties.insert("shellIntegration", openObject);
    sessionProperties.insert("elevationMethods", array(enumeration({"sudo", "su"})));
    sessionItem.insert("properties", sessionProperties);
    dataSchemas.insert("novaterm_list_sessions", object({{"instanceId", text}, {"applicationVersion", text},
        {"nextCursor", nullableText}, {"sessions", array(sessionItem)}}));
    const auto commandState = object({{"state", enumeration({"none", "submitted", "running", "finished", "unknown"})},
        {"executionId", text}, {"terminationConfirmed", boolean},
        {"exitCode", QJsonObject{{"type", QJsonArray{"integer", "null"}}}},
        {"result", enumeration({"success", "failure", "unknown"})},
        {"evidence", enumeration({"none", "shell_integration", "device_prompt"})},
        {"outputAttribution", enumeration({"shared_terminal"})}});
    const auto controlState = object({{"state", enumeration({"idle", "controlled", "released", "expired",
        "preempted", "revoked", "shell_reset"})}, {"ownedByThisClient", boolean}});
    const auto inputReadiness = object({{"canSubmitCommand", boolean}, {"canInteract", boolean},
        {"confidence", enumeration({"verified", "observed", "unknown"})},
        {"context", enumeration({"alternate_screen", "shell", "unknown"})}});
    const auto nullableBoolean = QJsonObject{{"type", QJsonArray{"boolean", "null"}}};
    const auto serialConfiguration = object({{"baudRate", unsignedInteger}, {"dataBits", unsignedInteger},
        {"parity", enumeration({"none", "even", "odd", "space", "mark"})},
        {"stopBits", QJsonObject{{"type", "number"}, {"enum", QJsonArray{1, 1.5, 2}}}},
        {"flowControl", enumeration({"none", "hardware", "software"})}});
    const auto serialStatus = object({{"generation", decimal}, {"connected", boolean},
        {"receivePendingBytes", unsignedInteger}, {"sendPendingBytes", unsignedInteger},
        {"deliveryPaused", boolean}, {"receiveFullEvents", decimal}, {"discardedReceiveBytes", decimal}});
    const auto pumpStatus = object({{"pendingBytes", unsignedInteger}, {"readPaused", boolean}, {"overloaded", boolean}});
    const auto nullable = [](const QJsonObject& value) {
        return QJsonObject{{"anyOf", QJsonArray{value, QJsonObject{{"type", "null"}}}}};
    };
    // Both legacy captures and compact observations are valid. Compact may omit unchanged
    // viewport/output, so legacy-only fields must not be advertised as always required.
    QJsonObject observationProperties{{"instanceId", text}, {"sessionId", text}, {"epoch", text},
        {"revision", decimal}, {"captureId", text}, {"capturedAt", text}, {"state", state}, {"transport", transport},
        {"title", text}, {"alternateScreen", boolean}, {"cursor", object({{"row", unsignedInteger}, {"column", unsignedInteger}})},
        {"viewport", array(openObject)}, {"recentOutput", array(openObject)},
        {"recentOutputStatus", enumeration({"pending", "busy", "unavailable"})},
        {"viewportPrefixMissing", boolean},
        {"coverage", enumeration({"bounded_summary"})}, {"historyMayPrecedeEpoch", boolean},
        {"sourceTruncated", boolean}, {"outputTruncated", boolean}, {"resetRequired", boolean},
        {"suppressedDuplicates", decimal}, {"nextToken", nullableText}, {"inputToken", nullableText},
        {"observationId", text}, {"modelRevision", decimal}, {"eventRevision", decimal}, {"sessionState", state},
        {"outputChanged", boolean}, {"screenChanged", boolean}, {"command", commandState},
        {"screenSize", object({{"columns", unsignedInteger}, {"rows", unsignedInteger}})},
        {"viewportPartial", boolean}, {"inputReadiness", inputReadiness},
        {"control", controlState}, {"lastCommand", commandState}, {"lastOperation", openObject},
        {"terminalConfiguration", object({{"lineEnding", enumeration({"cr", "lf", "crlf"})},
            {"remoteEcho", nullableBoolean}, {"promptConfigured", nullableBoolean}, {"serial", nullable(serialConfiguration)}})},
        {"ioStatus", object({{"sessionGeneration", decimal}, {"sampledAt", text},
            {"pump", nullable(pumpStatus)}, {"serial", nullable(serialStatus)}})},
        {"elevation", openObject}, {"wakeReason", enumeration({"initial", "command_finished", "attention_candidate",
            "diagnostic_candidate", "control_changed", "output_changed", "state_changed", "quiet", "deadline"})},
        {"projectionLimited", boolean}, {"sourceGap", boolean},
        {"omittedLines", QJsonObject{{"type", QJsonArray{"integer", "null"}}, {"minimum", 0}}},
        {"expandToken", nullableText}};
    const QJsonObject observation{{"type", "object"}, {"properties", observationProperties},
        {"additionalProperties", true}};
    const auto logPosition = object({{"lineId", decimal}, {"cellOffset", decimal},
        {"scalarOffset", unsignedInteger}, {"byteOffset", decimal}});
    const auto log = object({{"instanceId", text}, {"sessionId", text}, {"epoch", text},
        {"source", enumeration({"log"})}, {"coverage", enumeration({"committed_history"})},
        {"historyMayPrecedeEpoch", boolean}, {"capturedAt", text}, {"cacheGeneration", decimal},
        {"status", enumeration({"ok", "gap", "invalidated", "pending", "busy", "unavailable"})},
        {"fragments", array(object({{"lineId", decimal}, {"byteOffset", decimal}, {"text", text}, {"lineComplete", boolean}, {"hardBreak", boolean}}))},
        {"nextPosition", logPosition}, {"earliestPosition", logPosition}, {"sampledEndPosition", logPosition},
        {"nextToken", text}, {"earliestToken", text}, {"sampledEndToken", text}, {"clearToken", text},
        {"hasMore", boolean}, {"caughtUp", boolean}});
    dataSchemas.insert("novaterm_read_context", QJsonObject{{"anyOf", QJsonArray{observation, log}}});
    const QJsonObject operation{{"type", "object"}, {"properties", QJsonObject{{"id", text},
        {"status", enumeration({"queued", "submitted", "interrupted", "failed", "unknown"})},
        {"inputMayHaveBeenSent", boolean}, {"acceptedActionCount", unsignedInteger}}}, {"additionalProperties", true}};
    observationProperties.insert("operation", operation);
    observationProperties.insert("observation", observation);
    observationProperties.insert("elevationId", text);
    const QJsonObject interactionResult{{"type", "object"}, {"properties", observationProperties},
        {"additionalProperties", true}};
    dataSchemas.insert("novaterm_interact_terminal", interactionResult);
    dataSchemas.insert("novaterm_request_elevation", interactionResult);
    dataSchemas.insert("novaterm_search_context", object({{"captureId", text}, {"revision", decimal},
        {"matches", array(object({{"source", enumeration({"viewport", "recent_output"})},
            {"lineIndex", unsignedInteger}, {"startByte", unsignedInteger}, {"endByte", unsignedInteger}}))},
        {"limited", boolean}, {"sourceTruncated", boolean}, {"outputTruncated", boolean}}));
    const QJsonObject output{{"type", "object"},
        {"required", QJsonArray{"schemaVersion", "ok"}},
        {"properties", QJsonObject{{"schemaVersion", QJsonObject{{"const", 1}}},
            {"ok", QJsonObject{{"type", "boolean"}}}, {"data", QJsonObject{{"type", "object"}}},
            {"error", resultError}}},
        {"oneOf", QJsonArray{
            QJsonObject{{"properties", QJsonObject{{"ok", QJsonObject{{"const", true}}}}}, {"required", QJsonArray{"data"}}, {"not", QJsonObject{{"required", QJsonArray{"error"}}}}},
            QJsonObject{{"properties", QJsonObject{{"ok", QJsonObject{{"const", false}}}}}, {"required", QJsonArray{"error"}}, {"not", QJsonObject{{"required", QJsonArray{"data"}}}}}}},
        {"additionalProperties", false}};
    QJsonArray result;
    const auto add = [&](const char* capability, const char* description,
                         QJsonObject input, bool executes = false,
                         bool destructive = false) {
        static const auto registry = Capabilities::CapabilityRegistry::terminalCapabilities();
        const auto definition = registry.find(Capabilities::CapabilityId{QString::fromLatin1(capability)});
        if (!definition) return;
        const auto name = definition->mcpTool;
        auto outputSchema = output;
        auto properties = outputSchema.value("properties").toObject();
        properties.insert("data", dataSchemas.value(name));
        outputSchema.insert("properties", properties);
        result.append(QJsonObject{{"name", name}, {"description", description}, {"inputSchema", input},
            {"outputSchema", outputSchema}, {"annotations", QJsonObject{{"readOnlyHint", !executes},
            {"destructiveHint", destructive}, {"idempotentHint", !executes}, {"openWorldHint", executes}}}});
    };
    add("session.list", "Call first. Returns each tab's sessionId, epoch, targetLabel and connection status; every other terminal tool needs these exact values, never invented or reused from another tab. Disconnected tabs only support read_context with source=log. List again after reconnect or STALE_SESSION_EPOCH.",
        schema({{"limit", integerSchema(1, 200, 50)}, {"cursor", stringSchema()}}, {}));
    add("terminal.context.read", "Read the screen (default) or scrollback log of a listed session. Call before any input and again after input instead of assuming the result. Disconnected tabs support only source=log. For source=log pass exactly one of start (tail/oldest) or sinceToken, and omit includeViewport, expandToken, waitFor and waitMs.", schema(read, requiredIdentity));
    add("terminal.context.search", "Search literal text inside a captureId returned by read_context; it does not read new output. Use wait_text for future output and search_history for saved recordings.",
        schema(search, {"sessionId", "epoch", "captureId", "query"}));
    add("terminal.interact", "Send keys or text to a session you just observed with read_context. For a shell command, the prompt must be idle; use a command action only when canSubmitCommand=true, otherwise text followed by line_ending. Use a new operationId per new input. For commands that run longer than a few seconds use start_task. Then read_context or wait_text to see the result; submission is not success.",
        schema(interaction, {"sessionId", "epoch", "operationId", "actions"}), true, true);
    // 顶层 oneOf/allOf/anyOf 会被 Anthropic API 拒绝；mode 与 command 的组合约束由 validate() 执行。
    const auto elevationInput = schema(elevation, {"sessionId", "epoch", "operationId", "method", "mode"});
    add("terminal.elevation.request", "Request managed sudo/su only when elevationAvailable=true; never supply passwords. mode=command requires a single-line command; mode=shell must omit command. Currently unavailable because no trusted authentication adapter is installed.",
        elevationInput, true, true);
    for (const auto& tool : HistoryToolCodec::catalog()) result.append(tool);
    const auto clearInput = schema({{"sessionId", stringSchema(36)}, {"epoch", stringSchema(64)},
        {"operationId", stringSchema(36)}, {"scope", enumeration({"scrollback", "all"})},
        {"expectedGeneration", QJsonObject{{"type", "string"}, {"pattern", "^[1-9][0-9]*$"}, {"maxLength", 20}}}, {"clearToken", stringSchema(2048)}},
        {"sessionId", "epoch", "operationId", "scope", "expectedGeneration", "clearToken"});
    auto clearOutput = output;
    auto clearProperties = clearOutput.value("properties").toObject();
    clearProperties.insert("data", object({{"operationId", text}, {"scope", enumeration({"scrollback", "all"})},
        {"status", enumeration({"applied"})}, {"cacheGeneration", decimal}, {"baseline", log}}));
    clearOutput.insert("properties", clearProperties);
    result.append(QJsonObject{{"name", "novaterm_clear_terminal"},
        {"description", "Clear NovaTerm's local scrollback, or screen plus scrollback, only when the user asked for it. Does not stop programs or delete recordings. First read_context with source=log and pass its clearToken and cacheGeneration (as expectedGeneration)."},
        {"inputSchema", clearInput},
        {"outputSchema", clearOutput},
        {"annotations", QJsonObject{{"readOnlyHint", false}, {"destructiveHint", true}, {"idempotentHint", true}, {"openWorldHint", false}}}});
    // B3a 独立协议请求；旧九项终端领域联合及十三项兼容对象保持。
    auto waitData = schema({{"instanceId", text}, {"sessionId", text}, {"epoch", text},
        {"source", enumeration({"log", "screen"})},
        {"status", enumeration({"matched", "timeout", "cancelled", "gap", "invalidated", "scan_budget_exhausted"})},
        {"matched", boolean}, {"matchedTexts", array(openObject)}, {"scanBytes", unsignedInteger},
        {"cacheGeneration", decimal}, {"capturedAt", text}, {"context", text},
        {"evidenceKind", enumeration({"literal_text"})}, {"provesSuccess", QJsonObject{{"const", false}}},
        {"startToken", text}, {"nextToken", text}, {"nextPosition", logPosition},
        {"revision", decimal}, {"snapshotTruncated", boolean}, {"gap", openObject},
        {"sourceStatus", enumeration({"ok", "pending", "busy", "unavailable", "gap", "invalidated"})},
        {"resumeToken", text}, {"resumeExpiresInMs", unsignedInteger}},
        {"instanceId", "sessionId", "epoch", "source", "status", "matched", "matchedTexts", "scanBytes",
            "cacheGeneration", "capturedAt", "context", "evidenceKind", "provesSuccess"});
    const auto submission = object({{"operationId", text},
        {"status", enumeration({"queued", "submitted", "interrupted", "failed", "unknown"})},
        {"inputMayHaveBeenSent", boolean}});
    const auto stopSubmission = object({{"operationId", text},
        {"status", enumeration({"queued", "submitted", "interrupted", "failed", "unknown"})},
        {"inputMayHaveBeenSent", boolean}, {"reason", text}});
    auto taskData = schema({{"taskId", text}, {"operationId", text}, {"sessionId", text}, {"epoch", text},
        {"status", enumeration({"accepted", "running", "stop_requested", "completed", "unknown", "failed"})},
        {"accepted", boolean}, {"completed", boolean}, {"executionId", nullableText},
        {"exitCode", QJsonObject{{"type", QJsonArray{"integer", "null"}}}},
        {"terminationConfirmed", boolean}, {"evidenceKind", text}, {"submissionStatus", text},
        {"inputMayHaveBeenSent", boolean}, {"stopRequested", boolean}, {"reason", text},
        {"taskSubmission", submission},
        {"stopSubmission", QJsonObject{{"anyOf", QJsonArray{stopSubmission, QJsonObject{{"type", "null"}}}}}},
        {"baseline", log}, {"suggestedQueryMs", unsignedInteger}, {"output", log}, {"outputError", resultError}},
        {"taskId", "operationId", "sessionId", "epoch", "status", "accepted", "completed", "executionId",
            "exitCode", "terminationConfirmed", "evidenceKind", "submissionStatus", "inputMayHaveBeenSent",
            "stopRequested", "reason", "baseline", "suggestedQueryMs", "taskSubmission", "stopSubmission"});
    const auto workflow = [&](const char* name, const char* description,
                              QJsonObject input, bool writes, const QJsonObject& data) {
        auto workflowOutput = output; auto workflowProperties = workflowOutput.value("properties").toObject();
        workflowProperties.insert("data", data); workflowOutput.insert("properties", workflowProperties);
        result.append(QJsonObject{{"name", name}, {"description", description},
            {"inputSchema", input}, {"outputSchema", workflowOutput},
            {"annotations", QJsonObject{{"readOnlyHint", !writes},
                {"destructiveHint", writes}, {"idempotentHint", true}, {"openWorldHint", writes}}}});
    };
    auto waitText = identity;
    waitText.insert("source", enumeration({"log", "screen"}));
    waitText.insert("texts", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", 8},
        {"uniqueItems", true}, {"items", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}}});
    waitText.insert("match", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"any", "all"}}, {"default", "any"}});
    waitText.insert("caseSensitive", QJsonObject{{"type", "boolean"}, {"default", true}});
    auto waitSinceToken = stringSchema(1024);
    waitSinceToken.insert("description", "Log cursor only. Omit both tokens to start at the current log tail. Use either sinceToken or resumeToken.");
    waitText.insert("sinceToken", waitSinceToken);
    auto waitResumeToken = stringSchema(1024);
    waitResumeToken.insert("description", "Use a returned resumeToken and omit sinceToken. Keep the original source, texts, match, caseSensitive and screen start.");
    waitText.insert("resumeToken", waitResumeToken);
    auto waitStart = enumeration({"current", "next"});
    waitStart.insert("description", "Required for screen waits, including resume: scan the current screen or wait for the next screen change. Omit for log waits.");
    waitText.insert("start", waitStart);
    auto waitDuration = integerSchema(0, 30000, 0);
    waitDuration.insert("description", "Milliseconds to wait. Omission or 0 checks once; use a positive value to wait for future output.");
    waitText.insert("waitMs", waitDuration);
    waitText.insert("scanBytes", integerSchema(1, 1048576, 262144));
    workflow("novaterm_wait_text", "Observe literal text without sending input. Use a positive waitMs to wait; follow the source-specific cursor rules. A match does not prove command success.",
        schema(waitText, {"sessionId", "epoch", "source", "texts"}), false, waitData);
    auto startTask = identity;
    startTask.insert("inputToken", interaction.value("inputToken"));
    startTask.insert("operationId", interaction.value("operationId"));
    startTask.insert("actions", taskActions);
    startTask.insert("relaxedAdmission", interaction.value("relaxedAdmission"));
    startTask.insert("timeoutMs", integerSchema(1, 3600000, 600000));
    workflow("novaterm_start_task", "Start a long-running command once in an observed idle session, then poll query_task with the returned taskId. Do not call again for the same work while its status is unknown; query instead. Release actions are not allowed.",
        schema(startTask, {"sessionId", "epoch", "operationId", "actions"}), true, taskData);
    auto queryTask = identity;
    queryTask.insert("taskId", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 64}});
    auto startOperationId = operationId;
    startOperationId.insert("description", "Reuse the original start_task operationId to look up a task when taskId is unavailable. Supply exactly one of operationId or taskId.");
    queryTask.insert("operationId", startOperationId);
    queryTask.insert("sinceToken", stringSchema(1024));
    // taskId 与 operationId 二选一由 validate() 执行，不用顶层 oneOf（Anthropic API 不接受）。
    const auto queryInput = schema(queryTask, requiredIdentity);
    workflow("novaterm_query_task", "Read status and output of a task started by start_task in this conversation. Pass exactly one of taskId (preferred) or the original start operationId; never guess either. Continue output with sinceToken. completed with exitCode is the result; unknown status does not justify rerunning.", queryInput, false, taskData);
    auto stopTask = identity;
    stopTask.insert("taskId", queryTask.value("taskId"));
    stopTask.insert("operationId", interaction.value("operationId"));
    workflow("novaterm_stop_task", "Send Ctrl+C to a task started by start_task that still owns terminal input, using a new stop operationId. Then query_task; stop_requested is not confirmed termination. Do not use after a human has taken over the terminal.",
        schema(stopTask, {"sessionId", "epoch", "taskId", "operationId"}), true, taskData);
    const QJsonObject transferUuid{{"type", "string"}, {"format", "uuid"}, {"minLength", 36}, {"maxLength", 36}};
    const QJsonObject transferPath{{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}};
    auto localTransferPath = transferPath;
    localTransferPath.insert("description", "Absolute file path on the NovaTerm host, including the filename.");
    auto remoteTransferPath = transferPath;
    remoteTransferPath.insert("description",
        "Absolute file path on the SSH host, including the filename. Use a trusted existing parent directory that is not group- or world-writable; a path directly under /tmp is rejected.");
    const auto transferBytes = QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 9007199254740991.0}};
    auto nullableTransferBytes = transferBytes;
    nullableTransferBytes.insert("type", QJsonArray{"integer", "null"});
    const auto transferData = object({{"instanceId", text}, {"transferId", text}, {"sessionId", text},
        {"epoch", text}, {"operationId", text},
        {"state", enumeration({"accepted", "connecting", "uploading", "cancel_requested", "completed", "cancelled", "failed", "unknown"})},
        {"transferredBytes", transferBytes}, {"totalBytes", nullableTransferBytes}, {"published", boolean},
        {"publication", enumeration({"not_started", "published", "unknown"})},
        {"temporary", enumeration({"none", "removed", "retained", "unknown"})},
        {"errorCode", nullableText}, {"contentVerified", QJsonObject{{"const", false}}}});
    const auto confirmationData = object({{"instanceId", text}, {"state", enumeration({"confirmation_required", "declined"})},
        {"sessionId", text}, {"epoch", text}, {"operationId", text}, {"protocol", text},
        {"localPath", text}, {"remotePath", text}, {"target", text}, {"overwrite", boolean},
        {"confirmationToken", text}, {"expiresInMs", transferBytes}, {"message", text}});
    const auto withConfirmation = [&](const QJsonObject& data) {
        return QJsonObject{{"oneOf", QJsonArray{data, confirmationData}}};
    };
    const auto fileTransferInput = schema({{"sessionId", transferUuid}, {"epoch", stringSchema(64)},
        {"localPath", localTransferPath}, {"remotePath", remoteTransferPath}, {"operationId", operationId},
        {"overwrite", QJsonObject{{"type", "boolean"}, {"default", false}}}},
        {"sessionId", "epoch", "localPath", "remotePath", "operationId"});
    auto uploadInput = fileTransferInput;
    auto uploadProperties = uploadInput.value("properties").toObject();
    uploadProperties.insert("confirmationToken", stringSchema(64)); uploadProperties.insert("confirmed", boolean);
    uploadInput.insert("properties", uploadProperties);
    workflow("novaterm_upload_file", "Upload a file from the NovaTerm host to a connected SSH session (not serial). Both paths are absolute and include the filename. On confirmation_required, show the details to the user and repeat the call with confirmationToken only after they accept; never auto-confirm. Then query_transfer with the transferId. overwrite defaults to false.",
        uploadInput, true, withConfirmation(transferData));
    auto sharedTransferData = transferData;
    auto sharedProperties = sharedTransferData.value("properties").toObject();
    sharedProperties.insert("state", enumeration({"accepted", "connecting", "uploading", "downloading", "cancel_requested", "completed", "cancelled", "failed", "unknown"}));
    sharedTransferData.insert("properties", sharedProperties);
    const auto transferInput = schema({{"transferId", transferUuid}}, {"transferId"});
    workflow("novaterm_query_transfer", "Check an SSH upload/download using the transferId it returned. Inspect publication and cleanup facts; unknown publication does not justify a new transfer. Use query_serial_transfer for UART.",
        transferInput, false, sharedTransferData);
    workflow("novaterm_cancel_transfer", "Cancel an SSH upload/download by its transferId, then query_transfer until terminal. Cancellation does not undo an already published file.",
        transferInput, true, sharedTransferData);
    auto serialRemoteName = stringSchema(255);
    serialRemoteName.insert("minLength", 1);
    serialRemoteName.insert("description", "Optional filename only, with no directory or path separators. Omit to use the local basename. The receiver chooses the destination directory.");
    auto serialUploadInput = schema({{"sessionId", transferUuid}, {"epoch", stringSchema(64)},
        {"localPath", localTransferPath}, {"remoteName", serialRemoteName}, {"operationId", operationId},
        {"confirmationToken", stringSchema(64)}, {"confirmed", boolean}},
        {"sessionId", "epoch", "localPath", "operationId"});
    const auto serialData = object({{"instanceId", text}, {"transferId", text}, {"sessionId", text}, {"epoch", text},
        {"operationId", text}, {"protocol", QJsonObject{{"const", "zmodem"}}},
        {"state", enumeration({"accepted", "sending", "cancel_requested", "completed", "skipped", "cancelled", "failed", "unknown"})},
        {"confirmedBytes", transferBytes}, {"totalBytes", nullableTransferBytes},
        {"completedFiles", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
        {"protocolCompleted", boolean}, {"fileConfirmed", boolean},
        {"remotePublication", QJsonObject{{"const", "unknown"}}}, {"contentVerified", QJsonObject{{"const", false}}},
        {"timeoutMs", QJsonObject{{"type", QJsonArray{"integer", "null"}}, {"minimum", 0}, {"maximum", 3600000}}},
        {"errorCode", nullableText}});
    workflow("novaterm_upload_serial_file", "Send a local file to a serial (UART) session using ZMODEM; not for SSH. The user prepares the receiver; never auto-start rz. On confirmation_required, show the details and repeat with confirmationToken only after the user accepts; never auto-confirm. Then query_serial_transfer. Destination and overwrite are receiver-controlled.",
        serialUploadInput, true, withConfirmation(serialData));
    workflow("novaterm_query_serial_transfer", "Check a UART transfer using the transferId upload_serial_file returned. protocolCompleted and fileConfirmed are separate facts; skipped is not delivery, and remote publication remains unknown.",
        transferInput, false, serialData);
    workflow("novaterm_cancel_serial_transfer", "Cancel the original UART transfer by transferId, then query_serial_transfer until terminal. Cancellation cannot delete or roll back the receiver's file.",
        transferInput, true, serialData);
    workflow("novaterm_download_file", "Download a file from a connected SSH session (not serial) to an absolute localPath on the NovaTerm host, then query_transfer. Existing local files require explicit overwrite=true; publication describes the local destination.",
        fileTransferInput, true, sharedTransferData);
    for (qsizetype i = 0; i < result.size(); ++i)
        result[i] = Presentation::decorate(result[i].toObject());
    return result;
    }();
    return catalog;
}

QString ToolCodec::validate(const QString& name, const QJsonObject& arguments)
{
    if (HistoryToolCodec::known(name)) return HistoryToolCodec::validate(name, arguments);
    if (name == "novaterm_clear_terminal") {
        const auto text = arguments.value("expectedGeneration").toString();
        bool valid = false; const auto value = text.toULongLong(&valid);
        if (!valid || value == 0 || QString::number(value) != text)
            return "Invalid argument: expectedGeneration";
        if (arguments.value("clearToken").toString().isEmpty()) return "Invalid argument: clearToken";
    }
    QJsonObject input;
    for (const auto& tool : catalog()) {
        if (tool.toObject().value("name").toString() == name)
            input = tool.toObject().value("inputSchema").toObject();
    }
    if (input.isEmpty())
        return QStringLiteral("Unknown tool.");
    if (const auto missing = Presentation::missingFieldsMessage(arguments); !missing.isEmpty()) return missing;
    for (const auto& key : input.value("required").toArray()) {
        if (!arguments.contains(key.toString()))
            return QStringLiteral("Missing required argument: %1").arg(key.toString());
    }
    const auto properties = input.value("properties").toObject();
    for (auto it = arguments.begin(); it != arguments.end(); ++it) {
        if (!properties.contains(it.key()))
            return QStringLiteral("Unknown argument: %1").arg(it.key().left(64));
        if (Presentation::isField(it.key())) {
            const auto presentationRule = properties.value(it.key()).toObject();
            if (!Presentation::validValue(it.value())
                || (presentationRule.contains("const") && it.value() != presentationRule.value("const")))
                return "Invalid argument: " + it.key();
            continue; // Display text never enters typed requests or replay fingerprints.
        }
        const auto rule = properties.value(it.key()).toObject();
        const auto value = it.value();
        bool valid = validSchemaValue(value, rule);
        if (rule.value("type") == "string") {
            const auto text = value.toString();
            if (it.key() == "sessionId" || it.key() == "operationId")
                valid = valid && !QUuid(text).isNull() && QUuid(text).toString(QUuid::WithoutBraces) == text;
            if (it.key() == "query")
                valid = valid && !text.contains('\n') && !text.contains('\r');
        }
        if (!valid)
            return QStringLiteral("Invalid argument: %1").arg(it.key());
    }
    if (name == "novaterm_upload_file" || name == "novaterm_download_file" || name == "novaterm_query_transfer" || name == "novaterm_cancel_transfer"
        || name == "novaterm_upload_serial_file" || name == "novaterm_query_serial_transfer" || name == "novaterm_cancel_serial_transfer") {
        if (arguments.contains("transferId")) {
            const auto id = arguments.value("transferId").toString();
            if (QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id) return "Invalid argument: transferId";
        }
        if (name == "novaterm_upload_file" || name == "novaterm_download_file" || name == "novaterm_upload_serial_file") {
            if (!splitTransferPath(arguments.value("localPath").toString(), false)) return "Invalid argument: localPath";
            if (name != "novaterm_upload_serial_file" && !splitTransferPath(arguments.value("remotePath").toString(), true))
                return "Invalid argument: remotePath";
            if (arguments.contains("remoteName")) {
                const auto remote = splitTransferPath("/" + arguments.value("remoteName").toString(), true);
                if (!remote || remote->root != "/") return "Invalid argument: remoteName";
            }
            if (arguments.contains("confirmationToken") != arguments.contains("confirmed"))
                return "confirmationToken and confirmed must be supplied together.";
            if (arguments.contains("confirmationToken") && arguments.value("confirmationToken").toString().isEmpty())
                return "Invalid argument: confirmationToken";
        }
    }
    if (name == "novaterm_read_context") {
        const bool log = arguments.value("source") == "log";
        if (log) {
            if (arguments.contains("start") == arguments.contains("sinceToken"))
                return QStringLiteral("Log reads require exactly one of start or sinceToken.");
            if (arguments.contains("sinceToken") && arguments.value("sinceToken").toString().isEmpty())
                return QStringLiteral("Log sinceToken must not be empty.");
            if (arguments.contains("expandToken") || arguments.contains("waitFor")
                || arguments.value("waitMs").toInt() != 0 || arguments.value("includeViewport").toBool())
                return QStringLiteral("Log reads cannot expand, wait or include viewport.");
        } else if (arguments.contains("start"))
            return QStringLiteral("start is only valid for source=log.");
    }
    if (name == "novaterm_read_context" && arguments.contains("expandToken")) {
        if (arguments.contains("sinceToken"))
            return QStringLiteral("expandToken and sinceToken are mutually exclusive.");
        if (arguments.value("waitMs").toInt() != 0)
            return QStringLiteral("Expansion cannot wait for new terminal events.");
    }
    if (name == "novaterm_interact_terminal" || name == "novaterm_start_task") {
        const auto actions = terminalActions(arguments.value("actions").toArray());
        const auto invalid = validateTerminalActions(actions);
        if (!invalid.isEmpty()) return invalid;
        if (arguments.value("relaxedAdmission").toBool()) {
            const auto relaxed = validateRelaxedTerminalActions(actions, arguments.contains("replyToExecutionId"));
            if (!relaxed.isEmpty()) return relaxed;
        }
        if (name == "novaterm_start_task" && std::any_of(actions.begin(), actions.end(), [](const auto& action) {
            return std::holds_alternative<ReleaseAction>(action);
        })) return "Task start requires input, not release.";
    }
    if (name == "novaterm_wait_text") {
        if (arguments.contains("sinceToken") && arguments.contains("resumeToken"))
            return "sinceToken and resumeToken are mutually exclusive.";
        for (const auto& field : QStringList{"sinceToken", "resumeToken"})
            if (arguments.contains(field) && arguments.value(field).toString().isEmpty())
                return "Wait tokens must not be empty.";
        if (arguments.value("source") == "screen") {
            if (!arguments.contains("start") || arguments.contains("sinceToken"))
                return "Screen wait requires start and cannot use log sinceToken.";
        } else if (arguments.contains("start")) return "Log wait starts at sinceToken or current tail.";
    }
    if (name == "novaterm_query_task") {
        if (arguments.contains("taskId") == arguments.contains("operationId"))
            return "Query requires exactly one of taskId or operationId.";
        if (arguments.contains("sinceToken") && arguments.value("sinceToken").toString().isEmpty())
            return "sinceToken must not be empty.";
    }

    if (name == "novaterm_request_elevation") {
        const bool commandMode = arguments.value("mode") == "command";
        if (commandMode != arguments.contains("command"))
            return QStringLiteral("command is required only in command mode.");
        if (commandMode && hasControlCharacters(arguments.value("command").toString()))
            return QStringLiteral("command must be a single line without C0 or DEL characters.");
    }
    return {};
}

namespace {

/** @brief 读取有界整数；Schema 已校验，这里再夹取一次防止越界调用方。 */
int boundedInt(const QJsonObject& arguments, const char* key, int fallback,
               int minimum, int maximum)
{
    return std::clamp(arguments.value(QLatin1String(key)).toInt(fallback), minimum, maximum);
}

QString textArgument(const QJsonObject& arguments, const char* key)
{
    return arguments.value(QLatin1String(key)).toString();
}

[[nodiscard]] std::optional<SessionReference> sessionReference(const QJsonObject& arguments)
{
    const auto session = parseUuidId<SessionId>(textArgument(arguments, "sessionId"));
    const auto epoch = parseBoundedId<Epoch>(textArgument(arguments, "epoch"), 64);
    if (!session || !epoch)
        return std::nullopt;
    return SessionReference{*session, *epoch};
}

[[nodiscard]] std::optional<std::chrono::milliseconds> optionalDuration(
    const QJsonObject& arguments, const char* key)
{
    if (!arguments.contains(QLatin1String(key)))
        return std::nullopt;
    return std::chrono::milliseconds{
        boundedInt(arguments, key, 0, 0, Budget::MaxTerminalWaitMs)};
}

[[nodiscard]] std::optional<ProjectionMode> optionalProjection(const QJsonObject& arguments)
{
    if (!arguments.contains(QStringLiteral("responseMode")))
        return std::nullopt;
    return textArgument(arguments, "responseMode") == QLatin1String("compact")
        ? ProjectionMode::Compact : ProjectionMode::Full;
}

[[nodiscard]] std::optional<WaitCondition> optionalWait(const QJsonObject& arguments)
{
    if (!arguments.contains(QStringLiteral("waitFor")))
        return std::nullopt;
    const auto value = textArgument(arguments, "waitFor");
    if (value == QLatin1String("completion"))
        return WaitCondition::Completion;
    if (value == QLatin1String("change"))
        return WaitCondition::Change;
    return WaitCondition::Attention;
}

[[nodiscard]] SearchScope searchScope(const QJsonObject& arguments)
{
    const auto value = textArgument(arguments, "scope");
    if (value == QLatin1String("viewport"))
        return SearchScope::Viewport;
    if (value == QLatin1String("recent_output"))
        return SearchScope::RecentOutput;
    return SearchScope::Both;
}

[[nodiscard]] std::vector<KeyModifier> keyModifiers(const QJsonArray& values)
{
    std::vector<KeyModifier> result;
    result.reserve(std::size_t(values.size()));
    for (const auto& value : values) {
        const auto name = value.toString();
        if (name == QLatin1String("Shift"))
            result.push_back(KeyModifier::Shift);
        else if (name == QLatin1String("Alt"))
            result.push_back(KeyModifier::Alt);
        else if (name == QLatin1String("Ctrl"))
            result.push_back(KeyModifier::Ctrl);
    }
    return result;
}

[[nodiscard]] std::vector<TerminalAction> terminalActions(const QJsonArray& values)
{
    std::vector<TerminalAction> result;
    result.reserve(std::size_t(values.size()));
    for (const auto& value : values) {
        const auto action = value.toObject();
        const auto type = action.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("text")) {
            result.emplace_back(TextAction{action.value(QStringLiteral("text")).toString()});
        } else if (type == QLatin1String("paste")) {
            result.emplace_back(PasteAction{action.value(QStringLiteral("text")).toString()});
        } else if (type == QLatin1String("key")) {
            KeyAction key;
            key.key = action.value(QStringLiteral("key")).toString();
            key.modifiers = keyModifiers(action.value(QStringLiteral("modifiers")).toArray());
            result.emplace_back(std::move(key));
        } else if (type == QLatin1String("line_ending")) {
            result.emplace_back(LineEndingAction{});
        } else if (type == QLatin1String("command")) {
            result.emplace_back(CommandAction{action.value(QStringLiteral("command")).toString()});
        } else if (type == QLatin1String("release")) {
            result.emplace_back(ReleaseAction{});
        }
    }
    return result;
}

} // namespace

bool ToolCodec::isKnownTool(const QString& name)
{
    static const auto registry = Capabilities::CapabilityRegistry::implementedCapabilities();
    return registry.findByMcpTool(name).has_value();
}

Result<ToolRequest> ToolCodec::decode(const QString& name, const QJsonObject& arguments)
{
    if (HistoryToolCodec::known(name)) return Error{ErrorCode::InvalidArgument, "Use the history protocol decoder."};
    const QString invalid = validate(name, arguments);
    if (!invalid.isEmpty())
        return Error{ErrorCode::InvalidArgument, invalid};
    if (name == QLatin1String("novaterm_list_sessions")) {
        ListSessionsRequest request;
        request.limit = boundedInt(arguments, "limit", 50, 1, 200);
        if (arguments.contains(QStringLiteral("cursor")))
            request.cursor = textArgument(arguments, "cursor");
        return ToolRequest{std::move(request)};
    }
    const auto reference = sessionReference(arguments);
    if (!reference)
        return Error{ErrorCode::InvalidArgument, QStringLiteral("Invalid session identity.")};
    if (name == QLatin1String("novaterm_read_context")) {
        ReadContextRequest request;
        request.source = arguments.value("source") == "log" ? ContextSource::Log : ContextSource::Observation;
        if (arguments.contains("start")) request.start = arguments.value("start") == "tail"
            ? LogInitialPosition::Tail : LogInitialPosition::Oldest;
        request.session = reference->session;
        request.epoch = reference->epoch;
        if (arguments.contains(QStringLiteral("sinceToken")))
            request.sinceToken = textArgument(arguments, "sinceToken");
        if (arguments.contains(QStringLiteral("includeViewport")))
            request.includeViewport =
                arguments.value(QStringLiteral("includeViewport")).toBool(true);
        if (arguments.contains(QStringLiteral("maxBytes")))
            request.maxBytes = boundedInt(arguments, "maxBytes", 65536, 1,
                int(Budget::MaxTextBytes));
        if (arguments.contains(QStringLiteral("maxLines")))
            request.maxLines = boundedInt(arguments, "maxLines", 256, 1, Budget::MaxFullLines);
        request.projection = optionalProjection(arguments);
        request.waitFor = optionalWait(arguments);
        request.wait = optionalDuration(arguments, "waitMs");
        if (arguments.contains(QStringLiteral("expandToken")))
            request.expandToken = textArgument(arguments, "expandToken");
        return ToolRequest{std::move(request)};
    }
    if (name == QLatin1String("novaterm_search_context")) {
        SearchContextRequest request;
        const auto capture =
            parseBoundedId<CaptureId>(textArgument(arguments, "captureId"), 64);
        if (!capture)
            return Error{ErrorCode::InvalidArgument, QStringLiteral("Invalid argument: captureId")};
        request.session = reference->session;
        request.epoch = reference->epoch;
        request.capture = *capture;
        request.query = textArgument(arguments, "query");
        request.scope = searchScope(arguments);
        request.caseSensitive =
            arguments.value(QStringLiteral("caseSensitive")).toBool(true);
        request.maxMatches = boundedInt(arguments, "maxMatches", 20, 1, 100);
        return ToolRequest{std::move(request)};
    }
    if (name == QLatin1String("novaterm_interact_terminal")) {
        InteractTerminalRequest request;
        const auto operation = parseUuidId<OperationId>(textArgument(arguments, "operationId"));
        if (!operation) {
            return Error{ErrorCode::InvalidArgument,
                QStringLiteral("Invalid argument: operationId")};
        }
        request.session = reference->session;
        request.epoch = reference->epoch;
        request.inputToken = textArgument(arguments, "inputToken");
        request.operation = *operation;
        request.actions = terminalActions(arguments.value(QStringLiteral("actions")).toArray());
        request.wait = optionalDuration(arguments, "waitMs");
        request.waitFor = optionalWait(arguments);
        request.projection = optionalProjection(arguments);
        if (arguments.contains(QStringLiteral("replyToExecutionId"))) {
            const auto reply = textArgument(arguments, "replyToExecutionId");
            if (!reply.isEmpty()) {
                const auto execution = parseBoundedId<ExecutionId>(reply, 64);
                if (!execution) {
                    return Error{ErrorCode::InvalidArgument,
                        QStringLiteral("Invalid argument: replyToExecutionId")};
                }
                request.replyToExecution = *execution;
            }
        }
        request.requireVerifiedReady =
            arguments.value(QStringLiteral("requireVerifiedReady")).toBool(false);
        request.requireRelaxedPermission = arguments.value("relaxedAdmission").toBool();
        return ToolRequest{std::move(request)};
    }
    if (name == QLatin1String("novaterm_request_elevation")) {
        RequestElevationRequest request;
        const auto operation = parseUuidId<OperationId>(textArgument(arguments, "operationId"));
        if (!operation) {
            return Error{ErrorCode::InvalidArgument,
                QStringLiteral("Invalid argument: operationId")};
        }
        request.session = reference->session;
        request.epoch = reference->epoch;
        request.inputToken = textArgument(arguments, "inputToken");
        request.operation = *operation;
        request.method = textArgument(arguments, "method") == QLatin1String("su")
            ? ElevationMethod::Su : ElevationMethod::Sudo;
        request.mode = textArgument(arguments, "mode") == QLatin1String("shell")
            ? ElevationMode::Shell : ElevationMode::Command;
        if (request.mode == ElevationMode::Command)
            request.command = textArgument(arguments, "command");
        request.wait = optionalDuration(arguments, "waitMs");
        request.waitFor = optionalWait(arguments);
        request.projection = optionalProjection(arguments);
        return ToolRequest{std::move(request)};
    }
    return Error{ErrorCode::InvalidArgument, QStringLiteral("Unknown tool.")};
}

QJsonObject ToolCodec::encodeFailure(const Error& error)
{
    const QString name = QString::fromLatin1(errorCodeName(error.code));
    QJsonObject payload{{QStringLiteral("code"), name},
        {QStringLiteral("message"), error.message.isEmpty() ? name : error.message},
        {QStringLiteral("retryable"), error.retry && error.retry->retryable}};
    if (error.retry && error.retry->after.count() > 0)
        payload.insert(QStringLiteral("retryAfterMs"), int(error.retry->after.count()));
    return {{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("ok"), false},
        {QStringLiteral("error"), payload}};
}

QJsonArray ToolCodec::encodeActions(const std::vector<TerminalAction>& actions)
{
    QJsonArray result;
    const auto modifier = [](KeyModifier value) -> QString {
        switch (value) {
        case KeyModifier::Shift: return QStringLiteral("Shift");
        case KeyModifier::Alt: return QStringLiteral("Alt");
        case KeyModifier::Ctrl: return QStringLiteral("Ctrl");
        }
        return {};
    };
    for (const auto& action : actions) {
        std::visit([&result, &modifier](const auto& value) {
            using Type = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Type, TextAction>)
                result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("text"), value.text}});
            else if constexpr (std::is_same_v<Type, PasteAction>)
                result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("paste")},
                    {QStringLiteral("text"), value.text}});
            else if constexpr (std::is_same_v<Type, KeyAction>) {
                QJsonArray modifiers;
                for (const auto item : value.modifiers)
                    modifiers.append(modifier(item));
                result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("key")},
                    {QStringLiteral("key"), value.key},
                    {QStringLiteral("modifiers"), modifiers}});
            } else if constexpr (std::is_same_v<Type, LineEndingAction>)
                result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("line_ending")}});
            else if constexpr (std::is_same_v<Type, CommandAction>)
                result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("command")},
                    {QStringLiteral("command"), value.command}});
            else
                result.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("release")}});
        }, action);
    }
    return result;
}

Result<ToolCall> ToolCodec::decodeCall(const QString& name, const QJsonObject& arguments)
{
    if (name == "novaterm_upload_serial_file" || name == "novaterm_query_serial_transfer" || name == "novaterm_cancel_serial_transfer") {
        const auto invalid = validate(name, arguments);
        if (!invalid.isEmpty()) return Error{ErrorCode::InvalidArgument, invalid};
        if (name == "novaterm_query_serial_transfer")
            return ToolCall{SerialFileTransferRequest{QuerySerialFileTransferRequest{arguments.value("transferId").toString()}}};
        if (name == "novaterm_cancel_serial_transfer")
            return ToolCall{SerialFileTransferRequest{CancelSerialFileTransferRequest{arguments.value("transferId").toString()}}};
        const auto reference = sessionReference(arguments);
        if (!reference) return Error{ErrorCode::InvalidArgument};
        const auto local = *splitTransferPath(arguments.value("localPath").toString(), false);
        return ToolCall{SerialFileTransferRequest{StartSerialFileUploadRequest{*reference,
            local.absolute, arguments.contains("remoteName") ? arguments.value("remoteName").toString() : local.name,
            arguments.value("operationId").toString(), arguments.value("confirmationToken").toString(),
            arguments.contains("confirmed") ? std::optional<bool>(arguments.value("confirmed").toBool()) : std::nullopt}}};
    }
    if (name == "novaterm_upload_file" || name == "novaterm_download_file" || name == "novaterm_query_transfer" || name == "novaterm_cancel_transfer") {
        const auto invalid = validate(name, arguments);
        if (!invalid.isEmpty()) return Error{ErrorCode::InvalidArgument, invalid};
        if (name == "novaterm_query_transfer")
            return ToolCall{FileTransferRequest{QueryFileTransferRequest{arguments.value("transferId").toString()}}};
        if (name == "novaterm_cancel_transfer")
            return ToolCall{FileTransferRequest{CancelFileTransferRequest{arguments.value("transferId").toString()}}};
        const auto reference = sessionReference(arguments);
        if (!reference) return Error{ErrorCode::InvalidArgument};
        const auto local = *splitTransferPath(arguments.value("localPath").toString(), false);
        const auto remote = *splitTransferPath(arguments.value("remotePath").toString(), true);
        if (name == "novaterm_download_file")
            return ToolCall{FileTransferRequest{StartFileDownloadRequest{*reference, local.absolute, remote.absolute,
                arguments.value("operationId").toString(), arguments.value("overwrite").toBool(false)}}};
        return ToolCall{FileTransferRequest{StartFileUploadRequest{*reference, local.absolute, remote.absolute,
            arguments.value("operationId").toString(), arguments.value("overwrite").toBool(false),
            arguments.value("confirmationToken").toString(),
            arguments.contains("confirmed") ? std::optional<bool>(arguments.value("confirmed").toBool()) : std::nullopt}}};
    }
    if (name == "novaterm_wait_text" || name == "novaterm_start_task"
        || name == "novaterm_query_task" || name == "novaterm_stop_task") {
        const auto invalid = validate(name, arguments);
        if (!invalid.isEmpty()) return Error{ErrorCode::InvalidArgument, invalid};
        const auto reference = sessionReference(arguments);
        if (!reference) return Error{ErrorCode::InvalidArgument};
        if (name == "novaterm_wait_text") {
            WaitTextRequest request;
            request.session = reference->session; request.epoch = reference->epoch;
            request.source = arguments.value("source") == "screen" ? WaitTextSource::Screen : WaitTextSource::Log;
            for (const auto& item : arguments.value("texts").toArray()) request.texts.append(item.toString());
            request.match = arguments.value("match") == "all" ? WaitTextMatch::All : WaitTextMatch::Any;
            request.caseSensitive = arguments.value("caseSensitive").toBool(true);
            request.screenStart = arguments.value("start") == "next" ? ScreenWaitStart::Next : ScreenWaitStart::Current;
            request.wait = std::chrono::milliseconds(arguments.value("waitMs").toInt());
            request.scanBytes = arguments.value("scanBytes").toInt(Budget::DefaultTextWaitScanBytes);
            if (arguments.contains("sinceToken")) request.sinceToken = arguments.value("sinceToken").toString();
            if (arguments.contains("resumeToken")) request.resumeToken = arguments.value("resumeToken").toString();
            return ToolCall{request};
        }
        if (name == "novaterm_start_task") return ToolCall{TerminalTaskRequest{StartTerminalTaskRequest{
            reference->session, reference->epoch, arguments.value("inputToken").toString(),
            OperationId{arguments.value("operationId").toString()}, terminalActions(arguments.value("actions").toArray()),
            std::chrono::milliseconds(arguments.value("timeoutMs").toInt(int(Budget::TerminalTaskDefaultTimeout.count()))),
            arguments.value("relaxedAdmission").toBool()}}};
        if (name == "novaterm_stop_task") return ToolCall{TerminalTaskRequest{StopTerminalTaskRequest{
            reference->session, reference->epoch, TaskId{arguments.value("taskId").toString()},
            OperationId{arguments.value("operationId").toString()}}}};
        QueryTerminalTaskRequest request; request.session = reference->session; request.epoch = reference->epoch;
        if (arguments.contains("taskId")) request.task = TaskId{arguments.value("taskId").toString()};
        if (arguments.contains("operationId")) request.operation = OperationId{arguments.value("operationId").toString()};
        if (arguments.contains("sinceToken")) request.sinceToken = arguments.value("sinceToken").toString();
        return ToolCall{TerminalTaskRequest{request}};
    }
    if (name == "novaterm_clear_terminal") {
        const auto invalid = validate(name, arguments);
        if (!invalid.isEmpty()) return Error{ErrorCode::InvalidArgument, invalid};
        const auto reference = sessionReference(arguments);
        const auto operation = parseUuidId<OperationId>(textArgument(arguments, "operationId"));
        if (!reference || !operation)
            return Error{ErrorCode::InvalidArgument, QStringLiteral("Invalid session identity or operationId.")};
        return ToolCall{ClearRequest{reference->session, reference->epoch, *operation,
            arguments.value("scope") == "all", arguments.value("expectedGeneration").toString().toULongLong(),
            arguments.value("clearToken").toString()}};
    }
    if (HistoryToolCodec::known(name)) {
        auto result = HistoryToolCodec::decode(name, arguments);
        if (const auto* error = errorIfAny(result)) return *error;
        return ToolCall{std::get<HistoryToolRequest>(std::move(result))};
    }
    auto result = decode(name, arguments);
    if (const auto* error = errorIfAny(result)) return *error;
    return ToolCall{std::get<ToolRequest>(std::move(result))};
}
QString ToolCodec::toolName(const ToolCall& request)
{
    if (const auto* transfer = std::get_if<SerialFileTransferRequest>(&request)) return std::visit([](const auto& value) -> QString {
        using Type = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Type, StartSerialFileUploadRequest>) return "novaterm_upload_serial_file";
        else if constexpr (std::is_same_v<Type, QuerySerialFileTransferRequest>) return "novaterm_query_serial_transfer";
        else return "novaterm_cancel_serial_transfer";
    }, *transfer);
    if (const auto* transfer = std::get_if<FileTransferRequest>(&request)) return std::visit([](const auto& value) -> QString {
        using Type = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Type, StartFileUploadRequest>) return "novaterm_upload_file";
        else if constexpr (std::is_same_v<Type, StartFileDownloadRequest>) return "novaterm_download_file";
        else if constexpr (std::is_same_v<Type, QueryFileTransferRequest>) return "novaterm_query_transfer";
        else return "novaterm_cancel_transfer";
    }, *transfer);

    if (std::holds_alternative<WaitTextRequest>(request)) return "novaterm_wait_text";
    if (const auto* task = std::get_if<TerminalTaskRequest>(&request)) return std::visit([](const auto& value) -> QString {
        using Type = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Type, StartTerminalTaskRequest>) return "novaterm_start_task";
        else if constexpr (std::is_same_v<Type, StopTerminalTaskRequest>) return "novaterm_stop_task";
        else return "novaterm_query_task";
    }, *task);
    if (std::holds_alternative<ClearRequest>(request)) return "novaterm_clear_terminal";
    if (const auto* history = std::get_if<HistoryToolRequest>(&request)) return HistoryToolCodec::toolName(*history);
    return toolName(std::get<ToolRequest>(request));
}
QString ToolCodec::toolName(const ToolRequest& request)
{
    static const auto registry = Capabilities::CapabilityRegistry::implementedCapabilities();
    const auto definition = registry.find(terminalCapability(request));
    return definition ? definition->mcpTool : QString{};
}

} // namespace NovaTerm::Mcp
