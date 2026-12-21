#include "ElaSpinBoxPrivate.h"

#include "ElaMenu.h"
#include "ElaSpinBox.h"
#include "ElaTheme.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QLineEdit>
#include <QTimer>
ElaSpinBoxPrivate::ElaSpinBoxPrivate(QObject* parent)
    : QObject{parent}
{
}

ElaSpinBoxPrivate::~ElaSpinBoxPrivate()
{
}

void ElaSpinBoxPrivate::onThemeChanged(ElaThemeType::ThemeMode themeMode)
{
    Q_Q(ElaSpinBox);
    _themeMode = themeMode;
    const QColor textColor = ElaThemeColor(_themeMode, BasicText);
    const QColor disabledColor = ElaThemeColor(_themeMode, BasicTextDisable);

    QPalette hostPalette = q->palette();
    hostPalette.setColor(QPalette::Active, QPalette::Text, textColor);
    hostPalette.setColor(QPalette::Inactive, QPalette::Text, textColor);
    hostPalette.setColor(QPalette::Disabled, QPalette::Text, disabledColor);
    q->setPalette(hostPalette);

    if (QLineEdit* edit = q->lineEdit())
    {
        const bool isInline = q->getButtonMode() == ElaSpinBoxType::Inline;
        const QString padding = isInline
            ? QStringLiteral("padding-left:10px;padding-bottom:3px;")
            : QStringLiteral("padding-bottom:3px;");
        // 先更新内联样式表中的显式字色，再写入调色板，避免 QStyleSheetStyle::unpolish 恢复旧主题调色板。
        edit->setStyleSheet(QStringLiteral(
            "QLineEdit{background-color:transparent;%1color:%2;}"
            "QLineEdit:disabled{color:%3;}")
            .arg(padding, textColor.name(QColor::HexRgb), disabledColor.name(QColor::HexRgb)));
        QPalette palette = edit->palette();
        palette.setColor(QPalette::Base, Qt::transparent);
        palette.setColor(QPalette::Active, QPalette::Text, textColor);
        palette.setColor(QPalette::Inactive, QPalette::Text, textColor);
        palette.setColor(QPalette::Disabled, QPalette::Text, disabledColor);
        edit->setPalette(palette);
        edit->update();
    }
}

ElaMenu* ElaSpinBoxPrivate::_createStandardContextMenu()
{
    Q_Q(ElaSpinBox);
    QLineEdit* lineEdit = q->lineEdit();
    ElaMenu* menu = new ElaMenu(q);
    menu->setMenuItemHeight(27);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction* action = nullptr;
    if (!lineEdit->isReadOnly())
    {
        action = menu->addElaIconAction(ElaIconType::ArrowRotateLeft, tr("撤销"), QKeySequence::Undo);
        action->setEnabled(lineEdit->isUndoAvailable());
        connect(action, &QAction::triggered, lineEdit, &QLineEdit::undo);

        action = menu->addElaIconAction(ElaIconType::ArrowRotateRight, tr("恢复"), QKeySequence::Redo);
        action->setEnabled(lineEdit->isRedoAvailable());
        connect(action, &QAction::triggered, lineEdit, &QLineEdit::redo);
        menu->addSeparator();
    }
#ifndef QT_NO_CLIPBOARD
    if (!lineEdit->isReadOnly())
    {
        action = menu->addElaIconAction(ElaIconType::KnifeKitchen, tr("剪切"), QKeySequence::Cut);
        action->setEnabled(!lineEdit->isReadOnly() && lineEdit->hasSelectedText() && lineEdit->echoMode() == QLineEdit::Normal);
        connect(action, &QAction::triggered, lineEdit, &QLineEdit::cut);
    }

    action = menu->addElaIconAction(ElaIconType::Copy, tr("复制"), QKeySequence::Copy);
    action->setEnabled(lineEdit->hasSelectedText() && lineEdit->echoMode() == QLineEdit::Normal);
    connect(action, &QAction::triggered, lineEdit, &QLineEdit::copy);

    if (!lineEdit->isReadOnly())
    {
        action = menu->addElaIconAction(ElaIconType::Paste, tr("粘贴"), QKeySequence::Paste);
        action->setEnabled(!lineEdit->isReadOnly() && !QGuiApplication::clipboard()->text().isEmpty());
        connect(action, &QAction::triggered, lineEdit, &QLineEdit::paste);
    }
#endif
    if (!lineEdit->isReadOnly())
    {
        action = menu->addElaIconAction(ElaIconType::DeleteLeft, tr("删除"));
        action->setEnabled(!lineEdit->isReadOnly() && !lineEdit->text().isEmpty() && lineEdit->hasSelectedText());
        connect(action, &QAction::triggered, this, [=](bool checked) {
            if (lineEdit->hasSelectedText())
            {
                int startIndex = lineEdit->selectionStart();
                int endIndex = lineEdit->selectionEnd();
                lineEdit->setText(lineEdit->text().remove(startIndex, endIndex - startIndex));
            }
        });
    }
    if (!menu->isEmpty())
    {
        menu->addSeparator();
    }
    action = menu->addAction(tr("全选"));
    action->setShortcut(QKeySequence::SelectAll);
    action->setEnabled(!lineEdit->text().isEmpty() && !(lineEdit->selectedText() == lineEdit->text()));
    connect(action, &QAction::triggered, q, &ElaSpinBox::selectAll);
    return menu;
}
