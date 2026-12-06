/** @file SerialHighlightRules.cpp
 *  Netcatty 默认终端关键词高亮规则，按规则顺序处理重叠匹配。
 *  每条规则显式声明数据驱动的 prefilterLiterals（任一命中才执行 PCRE2 正则），
 *  既保证快速跳过不相关输出行，也避免在渲染器内维护正则反解析器。
 */
#include "SerialHighlightRules.h"

namespace NovaTerm {
QVector<TerminalHighlightRule> serialLogHighlightRules()
{
    constexpr auto ci = QRegularExpression::CaseInsensitiveOption;
    const QString ipv4 = QStringLiteral(R"((?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d))");
    const QString ip = QStringLiteral(R"((?<![\w.])(?<!\bver\s)(?<!\bversion\s)(?:%1\.){3}%1(?![\w.]))").arg(ipv4);
    const QString ipv6 = QStringLiteral(R"((?<![\w:.])(?:(?:[0-9A-Fa-f]{1,4}:){7}[0-9A-Fa-f]{1,4}|(?:[0-9A-Fa-f]{1,4}:){1,7}:|(?:[0-9A-Fa-f]{1,4}:){1,6}:[0-9A-Fa-f]{1,4}|(?:[0-9A-Fa-f]{1,4}:){1,5}(?::[0-9A-Fa-f]{1,4}){1,2}|(?:[0-9A-Fa-f]{1,4}:){1,4}(?::[0-9A-Fa-f]{1,4}){1,3}|(?:[0-9A-Fa-f]{1,4}:){1,3}(?::[0-9A-Fa-f]{1,4}){1,4}|(?:[0-9A-Fa-f]{1,4}:){1,2}(?::[0-9A-Fa-f]{1,4}){1,5}|[0-9A-Fa-f]{1,4}:(?::[0-9A-Fa-f]{1,4}){1,6}|::(?:[0-9A-Fa-f]{1,4}:){0,6}[0-9A-Fa-f]{1,4})(?![\w:.]))");
    return {
        {QRegularExpression(QStringLiteral(R"(\[error\]|\[err\]|\berror\b|\bfail(ed)?\b|\bfatal\b|\bcritical\b|\bexception\b)"), ci),
         TerminalHighlightRole::Error,
         {QStringLiteral("err"), QStringLiteral("fail"), QStringLiteral("fatal"),
          QStringLiteral("critical"), QStringLiteral("exception")}},
        {QRegularExpression(QStringLiteral(R"(\[warn(ing)?\]|\bwarn(ing)?\b|\bcaution\b|\bdeprecated\b)"), ci),
         TerminalHighlightRole::Warning,
         {QStringLiteral("warn"), QStringLiteral("caution"), QStringLiteral("deprecated")}},
        {QRegularExpression(QStringLiteral(R"(\[ok\]|\bok\b|\bsuccess(ful)?\b|\bpassed\b|\bcompleted\b|\bdone\b)"), ci),
         TerminalHighlightRole::Success,
         {QStringLiteral("ok"), QStringLiteral("success"), QStringLiteral("passed"),
          QStringLiteral("completed"), QStringLiteral("done")}},
        {QRegularExpression(QStringLiteral(R"(\[info\]|\[notice\]|\[note\]|\bnotice\b|\bnote\b)"), ci),
         TerminalHighlightRole::Info,
         {QStringLiteral("[info]"), QStringLiteral("notice"), QStringLiteral("note")}},
        {QRegularExpression(QStringLiteral(R"(\[debug\]|\[trace\]|\[verbose\]|\bdebug\b|\btrace\b|\bverbose\b)"), ci),
         TerminalHighlightRole::Debug,
         {QStringLiteral("debug"), QStringLiteral("trace"), QStringLiteral("verbose")}},
        {QRegularExpression(QStringLiteral(R"REGEX((?:\bhttps?://\[[0-9A-Fa-f:.]+\](?::\d+)?(?:[/?#][^\s<>"'`]*)?(?<![.,;:!?\)}])|\b(?:https?://|www\.)[^\s<>"'`]+(?<![.,;:!?\])}])))REGEX"), ci),
         TerminalHighlightRole::Network,
         {QStringLiteral("http://"), QStringLiteral("https://"), QStringLiteral("www.")}},
        {QRegularExpression(ip, ci),
         TerminalHighlightRole::Network,
         {QStringLiteral(".")}},
        {QRegularExpression(ipv6, ci),
         TerminalHighlightRole::Network,
         {QStringLiteral(":")}},
        {QRegularExpression(QStringLiteral(R"(\b([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}\b)"), ci),
         TerminalHighlightRole::Network,
         {QStringLiteral(":"), QStringLiteral("-")}},
        {QRegularExpression(QStringLiteral(R"REGEX((?<=")(?:/|~/)[^"\r\n]+(?=")|(?<=')(?:/|~/)[^'\r\n]+(?=')|(?<![\w.:/"'\x{0080}-\x{FFFF}])(?:/|~/)[^\s"']+)REGEX"), ci),
         TerminalHighlightRole::Path,
         {QStringLiteral("/")}}
    };
}
} // namespace NovaTerm
