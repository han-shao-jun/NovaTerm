#include "ToolPresentation.h"
#include "HistoryToolCodec.h"
#include <QUuid>
#include <cmath>
#include <type_traits>
namespace NovaTerm::Mcp {
namespace {
QJsonObject text(int limit, bool nonempty = false) {
    return {{"type", "string"}, {"maxLength", limit}, {"minLength", nonempty ? 1 : 0}};
}
QJsonObject number(int maximum, int fallback) {
    return {{"type", "integer"}, {"minimum", 1}, {"maximum", maximum}, {"default", fallback}};
}
QJsonObject object(QJsonObject properties) {
    QJsonArray required;
    for (auto it = properties.begin(); it != properties.end(); ++it) required.append(it.key());
    return {{"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}};
}
QJsonObject array(QJsonObject items) { return {{"type", "array"}, {"items", items}}; }
QJsonObject outputData(const QString& name) {
    const QJsonObject string{{"type", "string"}}, boolean{{"type", "boolean"}}, bytes{{"type", "integer"}, {"minimum", 0}};
    const QJsonObject optionalString{{"type", QJsonArray{"string", "null"}}};
    const QJsonObject integrity{{"type", "string"}, {"enum", QJsonArray{"lossless", "known_gap", "unknown_tail", "recovered_unsealed"}}};
    if (name == "novaterm_list_captures") return object({{"captures", array(object({
        {"captureId", string}, {"createdAtMs", string}, {"active", boolean}, {"highWaterRecordId", string},
        {"sourceCompleteness", integrity}}))}, {"nextCursor", optionalString}});
    if (name == "novaterm_read_history") return object({{"records", array(object({
        {"recordId", string}, {"lastRecordId", string}, {"byteOffset", bytes}, {"byteCount", bytes}, {"base64", string},
        {"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"payload", "gap", "boundary"}}}},
        {"reason", string}, {"wallTimestampMs", string}, {"lostByteCount", optionalString}, {"lostRecordCount", optionalString}}))},
        {"byteCount", bytes}, {"highWaterRecordId", string}, {"sourceCompleteness", integrity}, {"truncated", boolean}, {"nextCursor", optionalString}});
    const auto range = object({{"recordId", string}, {"byteOffset", bytes}, {"byteCount", bytes}});
    return object({{"matches", array(object({{"ranges", array(range)}, {"evidenceId", string}}))},
        {"nextCursor", optionalString}, {"complete", boolean}, {"highWaterRecordId", string},
        {"sourceCompleteness", integrity}, {"projectionVersion", string}, {"projectionGaps", array(range)},
        {"reason", optionalString}, {"evidencePersistence", QJsonObject{{"const", "memory"}}},
        {"evidenceExpiresAt", string}, {"evidenceHash", string}});
}
}
QJsonArray HistoryToolCodec::catalog() {
    static const QJsonArray cached = [] {
        const QJsonObject output{{"type", "object"}, {"required", QJsonArray{"schemaVersion", "ok"}},
            {"properties", QJsonObject{{"schemaVersion", QJsonObject{{"const", 1}}},
                {"ok", QJsonObject{{"type", "boolean"}}}, {"data", QJsonObject{{"type", "object"}}},
                {"error", QJsonObject{{"type", "object"}}}}}, {"additionalProperties", false}};
        QJsonArray result;
        const auto add = [&](QString name, QString description, QJsonObject properties, QJsonArray required) {
            auto outputSchema = output;
            auto outputProperties = outputSchema.value("properties").toObject();
            outputProperties.insert("data", outputData(name));
            outputSchema.insert("properties", outputProperties);
            outputSchema.insert("oneOf", QJsonArray{
                QJsonObject{{"properties", QJsonObject{{"ok", QJsonObject{{"const", true}}}}}, {"required", QJsonArray{"data"}}, {"not", QJsonObject{{"required", QJsonArray{"error"}}}}},
                QJsonObject{{"properties", QJsonObject{{"ok", QJsonObject{{"const", false}}}}}, {"required", QJsonArray{"error"}}, {"not", QJsonObject{{"required", QJsonArray{"data"}}}}}});
            result.append(QJsonObject{{"name", name}, {"description", description},
                {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}}},
                {"outputSchema", outputSchema}, {"annotations", QJsonObject{{"readOnlyHint", true}, {"destructiveHint", false}, {"idempotentHint", true}, {"openWorldHint", false}}}});
        };
        add("novaterm_list_captures", "List saved recordings, including offline ones, and their captureIds for read_history or search_history. Does not start recording; use list_sessions for live terminals.",
            {{"limit", number(200, 50)}, {"cursor", text(1024)}}, {});
        add("novaterm_read_history", "Read original recording bytes as base64 using a captureId from list_captures. Page with cursor=nextCursor and preserve gap metadata; use read_context for the live screen.",
            {{"captureId", text(36, true)}, {"cursor", text(1024)}, {"maxBytes", number(65536, 65536)}}, {"captureId"});
        add("novaterm_search_history", "Find literal text in a saved recording; mode=raw_bytes takes base64 instead. Continue with cursor=nextCursor and unchanged criteria; incomplete scanning cannot prove absence.",
            {{"captureId", text(36, true)}, {"cursor", text(1024)}, {"query", text(5464, true)},
                {"mode", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"text", "raw_bytes"}}, {"default", "text"}}},
                {"maxMatches", number(128, 128)}}, {"captureId", "query"});
        for (qsizetype i = 0; i < result.size(); ++i) {
            result[i] = Presentation::decorate(result[i].toObject());
        }
        return result;
    }();
    return cached;
}
bool HistoryToolCodec::known(const QString& name) {
    return name == "novaterm_list_captures" || name == "novaterm_read_history" || name == "novaterm_search_history";
}
QString HistoryToolCodec::validate(const QString& name, const QJsonObject& args) {
    QJsonObject input;
    for (const auto& tool : catalog()) if (tool.toObject().value("name") == name) input = tool.toObject().value("inputSchema").toObject();
    if (input.isEmpty()) return "Unknown tool.";
    if (const auto missing = Presentation::missingFieldsMessage(args); !missing.isEmpty()) return missing;
    for (const auto& field : input.value("required").toArray()) if (!args.contains(field.toString())) return "Missing required argument: " + field.toString();
    const auto properties = input.value("properties").toObject();
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (!properties.contains(it.key())) return "Unknown argument: " + it.key().left(64);
        if (Presentation::isField(it.key())) {
            const auto presentationRule = properties.value(it.key()).toObject();
            if (!Presentation::validValue(it.value())
                || (presentationRule.contains("const") && it.value() != presentationRule.value("const")))
                return "Invalid argument: " + it.key();
            continue; // Display text never enters typed requests or replay fingerprints.
        }
        const auto rule = properties.value(it.key()).toObject();
        bool valid = true;
        if (rule.value("type") == "string") {
            const auto value = it.value().toString();
            valid = it.value().isString() && value.size() >= rule.value("minLength").toInt()
                && value.toUtf8().size() <= rule.value("maxLength").toInt(1024) && !value.contains(QChar::Null)
                && QString::fromUtf8(value.toUtf8()) == value;
            if (it.key() == "captureId") valid = valid && !QUuid(value).isNull() && QUuid(value).toString(QUuid::WithoutBraces) == value;
            if (rule.contains("enum")) valid = valid && rule.value("enum").toArray().contains(value);
        } else {
            const double value = it.value().toDouble();
            valid = it.value().isDouble() && std::isfinite(value) && std::floor(value) == value && value >= 1 && value <= rule.value("maximum").toInt();
        }
        if (!valid) return "Invalid argument: " + it.key();
    }
    if (name == "novaterm_search_history") {
        const auto query = args.value("query").toString().toUtf8();
        if (args.value("mode") == "raw_bytes") {
            const auto decoded = QByteArray::fromBase64(query, QByteArray::AbortOnBase64DecodingErrors);
            if (decoded.isEmpty() || decoded.size() > 4096 || decoded.toBase64() != query) return "Invalid argument: query";
        } else if (query.isEmpty() || query.size() > 4096) return "Invalid argument: query";
    }
    return {};
}
QString HistoryToolCodec::toolName(const HistoryToolRequest& request)
{
    if (std::holds_alternative<ListCapturesRequest>(request)) {
        return QStringLiteral("novaterm_list_captures");
    }
    if (std::holds_alternative<ReadHistoryRequest>(request)) {
        return QStringLiteral("novaterm_read_history");
    }
    return QStringLiteral("novaterm_search_history");
}
Result<HistoryToolRequest> HistoryToolCodec::decode(const QString& name, const QJsonObject& args) {
    const auto invalid = validate(name, args);
    if (!invalid.isEmpty()) return Error{ErrorCode::InvalidArgument, invalid};
    if (name == "novaterm_list_captures") return HistoryToolRequest{ListCapturesRequest{args.value("limit").toInt(50), args.value("cursor").toString()}};
    if (name == "novaterm_read_history") return HistoryToolRequest{ReadHistoryRequest{HistoryResourceId{args.value("captureId").toString()}, args.value("cursor").toString(), args.value("maxBytes").toInt(65536)}};
    SearchHistoryRequest value;
    value.capture = HistoryResourceId{args.value("captureId").toString()}; value.rawBytes = args.value("mode") == "raw_bytes";
    value.query = value.rawBytes ? QByteArray::fromBase64(args.value("query").toString().toLatin1()) : args.value("query").toString().toUtf8();
    value.cursor = args.value("cursor").toString(); value.maxMatches = args.value("maxMatches").toInt(128);
    return HistoryToolRequest{std::move(value)};
}
}
