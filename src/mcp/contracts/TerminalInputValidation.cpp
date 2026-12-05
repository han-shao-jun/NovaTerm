#include "TerminalInputValidation.h"
#include "Budget.h"
#include <QDataStream>
#include <QSet>
#include <QStringList>
#include <optional>
namespace NovaTerm::Mcp {
namespace {
// 单遍 UTF-16 扫描：同时检查空字符、孤立代理项与 UTF-8 字节长度，避免临时 toUtf8() 堆分配。
std::optional<qsizetype> validTextUtf8Bytes(const QString& text, qsizetype maxBytes)
{
    if (text.size() > maxBytes)
        return std::nullopt;
    qsizetype utf8Bytes = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const char16_t unit = text[i].unicode();
        if (unit == 0)
            return std::nullopt;
        if (QChar::isHighSurrogate(unit)) {
            if (++i >= text.size() || !text[i].isLowSurrogate())
                return std::nullopt;
            utf8Bytes += 4;
        } else if (QChar::isLowSurrogate(unit)) {
            return std::nullopt;
        } else if (unit <= 0x7Fu) {
            utf8Bytes += 1;
        } else if (unit <= 0x7FFu) {
            utf8Bytes += 2;
        } else {
            utf8Bytes += 3;
        }
        if (utf8Bytes > maxBytes)
            return std::nullopt;
    }
    return utf8Bytes;
}

bool controls(const QString& text)
{
    for (const auto character : text) {
        if (character.unicode() < 32 || character.unicode() == 127)
            return true;
    }
    return false;
}

bool validKey(const QString& key)
{
    static const QStringList named{"Enter", "Tab", "Backspace", "Escape", "Up", "Down", "Left", "Right",
        "Insert", "Delete", "Home", "End", "PageUp", "PageDown", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"};
    if (named.contains(key))
        return true;
    const auto scalars = key.toUcs4();
    return scalars.size() == 1 && QChar::isPrint(scalars.front());
}

QString validateTextAction(const QString& text, bool disallowControls, bool requireNonEmpty,
    qsizetype& totalBytes)
{
    const auto utf8Bytes = validTextUtf8Bytes(text, Budget::MaxTerminalActionTextBytes);
    if (!utf8Bytes || (requireNonEmpty && text.isEmpty()))
        return QStringLiteral("Invalid argument: actions");
    if (disallowControls && controls(text))
        return QStringLiteral("text and command cannot contain C0 or DEL characters.");
    totalBytes += *utf8Bytes;
    return {};
}

QString validateKeyAction(const TerminalAction& value)
{
    if (!validTextUtf8Bytes(value.text, 16) || !validKey(value.text))
        return QStringLiteral("Invalid terminal key.");
    QSet<int> modifiers;
    for (const auto modifier : value.modifiers) {
        const int number = static_cast<int>(modifier);
        if (number < static_cast<int>(KeyModifier::Shift)
            || number > static_cast<int>(KeyModifier::Ctrl)
            || modifiers.contains(number)) {
            return QStringLiteral("Invalid argument: actions");
        }
        modifiers.insert(number);
    }
    return {};
}
} // namespace

QString validateTerminalActions(const std::vector<TerminalAction>& actions)
{
    if (actions.empty() || actions.size() > static_cast<size_t>(Budget::MaxTerminalActions))
        return QStringLiteral("Invalid argument: actions");
    qsizetype totalBytes = 0;
    for (const auto& action : actions) {
        QString error;
        switch (action.kind) {
        case TerminalActionKind::Text:
            error = validateTextAction(action.text, /*disallowControls=*/true, /*requireNonEmpty=*/false, totalBytes);
            break;
        case TerminalActionKind::Paste:
            error = validateTextAction(action.text, /*disallowControls=*/false, /*requireNonEmpty=*/false, totalBytes);
            break;
        case TerminalActionKind::Command:
            error = validateTextAction(action.text, /*disallowControls=*/true, /*requireNonEmpty=*/true, totalBytes);
            if (error.isEmpty() && actions.size() != 1)
                error = QStringLiteral("command and release must be the only action.");
            break;
        case TerminalActionKind::Key:
            error = validateKeyAction(action);
            break;
        case TerminalActionKind::LineEnding:
            break;
        case TerminalActionKind::Release:
            if (actions.size() != 1)
                error = QStringLiteral("command and release must be the only action.");
            break;
        default:
            error = QStringLiteral("Invalid argument: actions");
            break;
        }
        if (!error.isEmpty())
            return error;
    }
    return totalBytes > Budget::MaxTerminalActionTextBytes
        ? QStringLiteral("Combined action text exceeds 16 KiB.")
        : QString{};
}

QString validateRelaxedTerminalActions(const std::vector<TerminalAction>& actions, bool replying)
{
    if (!replying) {
        if (actions.size() == 1 && actions.front().kind == TerminalActionKind::Command)
            return {};
        if (actions.size() == 2
            && actions.front().kind == TerminalActionKind::Text
            && !actions.front().text.isEmpty()
            && actions.back().kind == TerminalActionKind::LineEnding) {
            return {};
        }
    }
    return "relaxedAdmission requires one command or one text action followed by line_ending and cannot reply to running input.";
}

void appendTerminalActionsForHash(QDataStream& stream, const std::vector<TerminalAction>& actions)
{
    stream << quint32(actions.size());
    for (const auto& action : actions) {
        stream << quint8(action.kind);
        switch (action.kind) {
        case TerminalActionKind::Text:
        case TerminalActionKind::Paste:
        case TerminalActionKind::Command:
            stream << action.text;
            break;
        case TerminalActionKind::Key:
            stream << action.text << quint32(action.modifiers.size());
            for (const auto modifier : action.modifiers)
                stream << quint8(modifier);
            break;
        case TerminalActionKind::LineEnding:
        case TerminalActionKind::Release:
        default:
            break;
        }
    }
}
}
