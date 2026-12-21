/**
 * @file   TerminalHighlighting.h
 * @brief  终端输出高亮规则。
 *
 * 按正则匹配终端输出行，赋予 Error/Warning/Success/Prompt 等高亮角色。
 * 串口会话用它给 ERROR/WARNING 等关键字着色；普通 shell 会话一般不启用。
 */
#pragma once

#include "TerminalColorScheme.h"
#include <QRegularExpression>
#include <QString>
#include <QVector>

#include <algorithm>
#include <optional>

namespace NovaTerm {

// 高亮角色：决定匹配行的着色风格。
enum class TerminalHighlightRole
{
    Error,
    Warning,
    Success,
    Prompt,
    Info,
    Debug,
    Network,
    Path
};

inline QColor terminalHighlightColor(TerminalHighlightRole role, const TerminalColorScheme& scheme)
{
    switch (role) {
    case TerminalHighlightRole::Error: return QColor("#F87171");
    case TerminalHighlightRole::Warning: return QColor("#FBBF24");
    case TerminalHighlightRole::Success: return QColor("#34D399");
    case TerminalHighlightRole::Info: return QColor("#3B82F6");
    case TerminalHighlightRole::Debug: return QColor("#A78BFA");
    case TerminalHighlightRole::Network: return QColor("#EC4899");
    case TerminalHighlightRole::Path: return scheme.background.lightness() < 128
        ? QColor("#5EEAD4") : QColor("#006B61");
    case TerminalHighlightRole::Prompt: return scheme.foreground;
    }
    return scheme.foreground;
}

// 单条高亮规则：正则 + 角色 + 可选数据驱动字面量前置过滤。
// prefilterLiterals 为空时始终直接运行正则（保证零漏判）；非空时仅当行文本
// 包含其中任意一项（沿用 pattern 的大小写敏感选项）才执行正则匹配。
struct TerminalHighlightRule
{
    QRegularExpression pattern;
    TerminalHighlightRole role{TerminalHighlightRole::Warning};
    /// 可选预筛字面量（命中任一才执行正则）；为空时始终执行正则，保证零漏判。
    /// Renderer 不再自动从正则推导字面量：规则提供方须自行填写，否则该规则
    /// 会在每帧每个可见行上执行正则（热路径开销）。字面量必须是所有可能匹配
    /// 的必要子串，否则会漏判。
    QVector<QString> prefilterLiterals;
};

[[nodiscard]] inline bool ruleMatchesPrefilter(
    const TerminalHighlightRule& rule, const QString& text)
{
    if (rule.prefilterLiterals.isEmpty())
        return true;
    const Qt::CaseSensitivity sensitivity =
        rule.pattern.patternOptions().testFlag(
            QRegularExpression::CaseInsensitiveOption)
            ? Qt::CaseInsensitive
            : Qt::CaseSensitive;
    for (const QString& literal : rule.prefilterLiterals) {
        if (text.contains(literal, sensitivity))
            return true;
    }
    return false;
}

struct TerminalHighlightSpan {
    qsizetype start;
    qsizetype end;
    TerminalHighlightRole role;
    qsizetype priority;
};

inline QVector<TerminalHighlightSpan> terminalHighlightSpans(
    const QVector<TerminalHighlightRule>& rules, const QString& text)
{
    QVector<TerminalHighlightSpan> spans;
    for (qsizetype i = 0; i < rules.size(); ++i) {
        if (!ruleMatchesPrefilter(rules[i], text))
            continue;
        auto matches = rules[i].pattern.globalMatch(text);
        while (matches.hasNext()) {
            const auto match = matches.next();
            if (match.capturedLength() > 0)
                spans.append({match.capturedStart(), match.capturedEnd(), rules[i].role, i});
        }
    }
    std::sort(spans.begin(), spans.end(), [](const auto& a, const auto& b) {
        if (a.start != b.start) return a.start < b.start;
        if (a.priority != b.priority) return a.priority < b.priority;
        return a.end > b.end;
    });
    QVector<TerminalHighlightSpan> accepted;
    for (const auto& span : spans)
        if (accepted.isEmpty() || span.start >= accepted.back().end)
            accepted.append(span);
    return accepted;
}

// 按规则顺序逐条匹配，首个命中即返回其角色。这种顺序优先级对
// "FAILED, retry OK" 这类行很关键：错误必须先于成功关键字命中，
// 否则会被后续 success 规则掩盖。
inline std::optional<TerminalHighlightRole> matchTerminalHighlight(
    const QVector<TerminalHighlightRule>& rules,
    const QString& text)
{
    for (const TerminalHighlightRule& rule : rules) {
        if (!ruleMatchesPrefilter(rule, text))
            continue;
        if (rule.pattern.isValid() && rule.pattern.match(text).hasMatch())
            return rule.role;
    }
    return std::nullopt;
}

} // namespace NovaTerm
