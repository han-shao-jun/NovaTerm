#pragma once

#include "core/terminal/TerminalData.h"
#include <algorithm>
#include <QRect>
#include <QRegularExpression>
#include <QUrl>
#include <QVector>

namespace NovaTerm {

struct TerminalLink
{
    QString address;
    QVector<QRect> spans; // 文档坐标，每个矩形覆盖一行的连续列。
};

// 按显示顺序接收同一逻辑行的 Cell，保留 UTF-16 与终端列之间的多对多映射。
class TerminalLinkDetector
{
public:
    explicit TerminalLinkDetector(QPoint target) : _target(target) {}

    void append(const Cell& cell, int row, int column)
    {
        if (cell.isWideContinuation() || cell.wrapPadding)
            return;
        const QRect glyph(column, row, std::max(1, int(cell.width)), 1);
        if (glyph.contains(_target))
            _hit = _text.size();
        if (!cell.chars[0]) {
            _text += QLatin1Char(' ');
        } else {
            for (uint32_t cp : cell.chars) {
                if (!cp)
                    break;
                _text += QChar::fromUcs4(cp);
            }
        }
        while (_units.size() < _text.size())
            _units.push_back({glyph, cell.linkId});
    }

    uint32_t linkId() const { return _hit < 0 ? 0 : _units[_hit].id; }

    static bool isWebUrl(const QUrl& url)
    {
        return url.isValid() && !url.host().isEmpty()
            && (url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http"));
    }

    TerminalLink resolve(const QString& explicitTarget = {}) const
    {
        if (_hit < 0)
            return {};
        const auto id = linkId();
        qsizetype start = _hit;
        qsizetype end = _hit + 1;
        while (start > 0 && _units[start - 1].id == id)
            --start;
        while (end < _units.size() && _units[end].id == id)
            ++end;
        if (id)
            return makeLink(explicitTarget, start, end);

        static const QRegularExpression pattern(
            QStringLiteral(R"((?:https?://|www\.)[^\s<>"'`，。；！？、“”‘’（）【】《》]+)"),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        auto matches = pattern.globalMatchView(QStringView(_text).sliced(start, end - start));
        while (matches.hasNext()) {
            const auto match = matches.next();
            const qsizetype first = start + match.capturedStart();
            if (first > _hit)
                break;
            if (start + match.capturedEnd() <= _hit)
                continue;
            auto candidate = match.capturedView();
            // 仅去掉外围右括号，保留 IPv6 主机与路径内配对的括号。
            int parens = candidate.count(u')') - candidate.count(u'(');
            int brackets = candidate.count(u']') - candidate.count(u'[');
            while (!candidate.isEmpty()) {
                const auto last = candidate.back();
                if (last == u')' && parens > 0)
                    --parens;
                else if (last == u']' && brackets > 0)
                    --brackets;
                else if (!QStringView(u".,;:!?}").contains(last))
                    break;
                candidate.chop(1);
            }
            if (_hit >= first + candidate.size())
                return {};
            QString address = candidate.toString();
            if (address.startsWith(QStringLiteral("www."), Qt::CaseInsensitive))
                address.prepend(QStringLiteral("https://"));
            return makeLink(address, first, first + candidate.size());
        }
        return {};
    }

private:
    TerminalLink makeLink(const QString& address, qsizetype first, qsizetype end) const
    {
        const QUrl url(address, QUrl::StrictMode);
        if (!isWebUrl(url))
            return {};
        TerminalLink result;
        result.address = url.toString(QUrl::FullyEncoded);
        for (auto i = first; i < end; ++i) {
            const auto& glyph = _units[i].glyph;
            if (result.spans.isEmpty() || result.spans.last().y() != glyph.y())
                result.spans.push_back(glyph);
            else
                result.spans.last().setRight(glyph.right());
        }
        return result;
    }

    struct Unit { QRect glyph; uint32_t id; };
    QPoint _target;
    qsizetype _hit{-1};
    QString _text;
    QVector<Unit> _units;
};

} // namespace NovaTerm
