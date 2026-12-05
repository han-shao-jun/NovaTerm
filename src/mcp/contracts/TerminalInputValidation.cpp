#include "TerminalInputValidation.h"
#include "Budget.h"
#include <QDataStream>
#include <QSet>
#include <QStringList>
namespace NovaTerm::Mcp {
namespace {
bool validText(const QString& text)
{
    if (text.size() > Budget::MaxTerminalActionTextBytes || text.contains(QChar::Null)) return false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        if (text[i].isHighSurrogate()) {
            if (++i >= text.size() || !text[i].isLowSurrogate()) return false;
        } else if (text[i].isLowSurrogate()) return false;
    }
    return text.toUtf8().size() <= Budget::MaxTerminalActionTextBytes;
}
bool controls(const QString& text)
{
    for (const auto character : text) if (character.unicode() < 32 || character.unicode() == 127) return true;
    return false;
}
bool validKey(const QString& key)
{
    static const QStringList named{"Enter", "Tab", "Backspace", "Escape", "Up", "Down", "Left", "Right",
        "Insert", "Delete", "Home", "End", "PageUp", "PageDown", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"};
    if (named.contains(key)) return true;
    const auto scalars = key.toUcs4();
    return scalars.size() == 1 && QChar::isPrint(scalars.front());
}
QString validateTextAction(const QString& text, bool disallowControls, bool requireNonEmpty,
    qsizetype& totalBytes)
{
    if (!validText(text) || (requireNonEmpty && text.isEmpty())) {
        return QStringLiteral("Invalid argument: actions");
    }
    if (disallowControls && controls(text)) {
        return QStringLiteral("text and command cannot contain C0 or DEL characters.");
    }
    totalBytes += text.toUtf8().size();
    return {};
}

QString validateKeyAction(const TerminalAction& value)
{
    if (!validText(value.text) || value.text.toUtf8().size() > 16 || !validKey(value.text)) {
        return QStringLiteral("Invalid terminal key.");
    }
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
    if (actions.empty() || actions.size() > static_cast<size_t>(Budget::MaxTerminalActions)) {
        return QStringLiteral("Invalid argument: actions");
    }
    qsizetype totalBytes = 0;
    for (const auto& action : actions) {
        QString error;
        switch (action.kind) {
        case TerminalAction::Kind::Text:
            error = validateTextAction(action.text, /*disallowControls=*/true, /*requireNonEmpty=*/false, totalBytes);
            break;
        case TerminalAction::Kind::Paste:
            error = validateTextAction(action.text, /*disallowControls=*/false, /*requireNonEmpty=*/false, totalBytes);
            break;
        case TerminalAction::Kind::Command:
            error = validateTextAction(action.text, /*disallowControls=*/true, /*requireNonEmpty=*/true, totalBytes);
            if (error.isEmpty() && actions.size() != 1) {
                error = QStringLiteral("command and release must be the only action.");
            }
            break;
        case TerminalAction::Kind::Key:
            error = validateKeyAction(action);
            break;
        case TerminalAction::Kind::Release:
            if (actions.size() != 1) {
                error = QStringLiteral("command and release must be the only action.");
            }
            break;
        case TerminalAction::Kind::LineEnding:
            break;
        default:
            error = QStringLiteral("Invalid terminal action.");
            break;
        }
        if (!error.isEmpty()) {
            return error;
        }
    }
    return totalBytes > Budget::MaxTerminalActionTextBytes
        ? QStringLiteral("Combined action text exceeds 16 KiB.")
        : QString{};
}

QString validateRelaxedTerminalActions(const std::vector<TerminalAction>& actions, bool replying)
{
    if (!replying) {
        if (actions.size() == 1 && actions.front().kind == TerminalAction::Kind::Command)
            return {};
        if (actions.size() == 2
            && actions.front().kind == TerminalAction::Kind::Text
            && !actions.front().text.isEmpty()
            && actions.back().kind == TerminalAction::Kind::LineEnding) {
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
        case TerminalAction::Kind::Text:
        case TerminalAction::Kind::Paste:
        case TerminalAction::Kind::Command:
            stream << action.text;
            break;
        case TerminalAction::Kind::Key:
            stream << action.text << quint32(action.modifiers.size());
            for (const auto modifier : action.modifiers) {
                stream << quint8(modifier);
            }
            break;
        case TerminalAction::Kind::LineEnding:
        case TerminalAction::Kind::Release:
            break;
        }
    }
}
}
