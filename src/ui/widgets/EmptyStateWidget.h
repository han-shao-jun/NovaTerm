/**
 * @file   EmptyStateWidget.h
 * @brief  对齐 QML EmptyState.qml 的通用空状态占位组件（纯头文件）。
 *
 * 包含 48×48 圆形图标徽章（高度紧凑时自动隐藏）、标题、说明文案与可选行动按钮，
 * 随 ElaTheme 主题切换自动重绘。
 */
#pragma once

#include "ElaDef.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "ui/widgets/DialogThemeHelper.h"

#include <QColor>
#include <QPainter>
#include <QResizeEvent>
#include <QVBoxLayout>
#include <QWidget>

namespace NovaTerm::Ui {

/** @brief 48×48 圆形浅底图标徽章，内部居中绘制 ElaIcon。 */
class EmptyStateBadge final : public QWidget
{
public:
    explicit EmptyStateBadge(ElaIconType::IconName icon, QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setFixedSize(48, 48);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        _iconLabel = new ElaText(this);
        _iconLabel->setElaIcon(icon);
        _iconLabel->setTextPixelSize(20);
        _iconLabel->setAlignment(Qt::AlignCenter);
        layout->addWidget(_iconLabel, 0, Qt::AlignCenter);

        connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode) {
            update();
        });
    }

    void setIcon(ElaIconType::IconName icon)
    {
        if (_iconLabel)
            _iconLabel->setElaIcon(icon);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto mode = eTheme->getThemeMode();
        QColor fill = ElaThemeColor(mode, BasicBaseDeep);
        fill.setAlpha(mode == ElaThemeType::Dark ? 120 : 150);
        painter.setPen(QPen(ElaThemeColor(mode, BasicBorder), 1.0));
        painter.setBrush(fill);
        painter.drawEllipse(rect().adjusted(1, 1, -1, -1));
    }

private:
    ElaText* _iconLabel{nullptr};
};

/** @brief 通用空状态占位卡片（图标徽章 + 标题 + 说明 + 可选主操作按钮）。 */
class EmptyStateWidget final : public QWidget
{
public:
    explicit EmptyStateWidget(ElaIconType::IconName icon = ElaIconType::CircleInfo,
                              const QString& title = {},
                              const QString& description = {},
                              QWidget* parent = nullptr)
        : QWidget(parent)
    {
        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(16, 16, 16, 16);
        outer->setSpacing(0);
        outer->addStretch(1);

        auto* content = new QWidget(this);
        content->setMaximumWidth(320);
        auto* col = new QVBoxLayout(content);
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(8);

        _badge = new EmptyStateBadge(icon, content);
        col->addWidget(_badge, 0, Qt::AlignHCenter);

        _titleLabel = new ElaText(title, content);
        _titleLabel->setTextStyle(ElaTextType::BodyStrong);
        _titleLabel->setTextPixelSize(13);
        _titleLabel->setWordWrap(true);
        _titleLabel->setAlignment(Qt::AlignHCenter);
        _titleLabel->setVisible(!title.isEmpty());
        col->addWidget(_titleLabel);

        _descLabel = new ElaText(description, content);
        _descLabel->setTextStyle(ElaTextType::Caption);
        _descLabel->setTextPixelSize(12);
        _descLabel->setWordWrap(true);
        _descLabel->setAlignment(Qt::AlignHCenter);
        _descLabel->setVisible(!description.isEmpty());
        col->addWidget(_descLabel);

        _actionButton = new ElaPushButton(content);
        stylePrimaryButton(_actionButton, 30);
        _actionButton->setVisible(false);
        col->addWidget(_actionButton, 0, Qt::AlignHCenter);

        outer->addWidget(content, 0, Qt::AlignHCenter);
        outer->addStretch(1);

        connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode) {
            if (_actionButton)
                stylePrimaryButton(_actionButton, 30);
            update();
        });
    }

    [[nodiscard]] ElaPushButton* actionButton() const noexcept { return _actionButton; }

    void setIcon(ElaIconType::IconName icon)
    {
        if (_badge)
            _badge->setIcon(icon);
    }

    void setTitle(const QString& title)
    {
        if (_titleLabel) {
            _titleLabel->setText(title);
            _titleLabel->setVisible(!title.isEmpty());
        }
    }

    void setDescription(const QString& description)
    {
        if (_descLabel) {
            _descLabel->setText(description);
            _descLabel->setVisible(!description.isEmpty());
        }
    }

    void setActionText(const QString& text)
    {
        if (_actionButton) {
            _actionButton->setText(text);
            _actionButton->setVisible(!text.isEmpty());
            if (!text.isEmpty())
                stylePrimaryButton(_actionButton, 30);
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        if (_badge)
            _badge->setVisible(height() >= 145);
    }

private:
    EmptyStateBadge* _badge{nullptr};
    ElaText* _titleLabel{nullptr};
    ElaText* _descLabel{nullptr};
    ElaPushButton* _actionButton{nullptr};
};

} // namespace NovaTerm::Ui
