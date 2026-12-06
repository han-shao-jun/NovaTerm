/**
 * @file   VerticalTabWidget.cpp
 * @brief  垂直选项卡复合控件实现：完全使用 ElaScrollPageArea、ElaToolButton 与 ElaCentralStackedWidget。
 */
#include "VerticalTabWidget.h"
#include "DialogThemeHelper.h"

#include "ElaCentralStackedWidget.h"
#include "ElaScrollPageArea.h"
#include "ElaToolButton.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QStackedWidget>
#include <QVBoxLayout>

VerticalTabWidget::VerticalTabWidget(QWidget* parent)
    : QWidget(parent)
{
    auto* mainLayout = new QHBoxLayout(this);
    mainLayout->setContentsMargins(14, 12, 0, 8);
    mainLayout->setSpacing(6);

    // ── 左侧导航卡片（原装 ElaScrollPageArea + ElaToolButton）──
    auto* leftPanel = NovaTerm::Ui::createCardArea(this);
    leftPanel->setMinimumWidth(164);
    leftPanel->setMaximumWidth(188);
    leftPanel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    _buttonLayout = new QVBoxLayout(leftPanel);
    _buttonLayout->setContentsMargins(8, 10, 8, 10);
    _buttonLayout->setSpacing(6);
    _buttonLayout->addStretch();   // 底部弹簧，按钮从上方堆叠
    mainLayout->addWidget(leftPanel);

    // ── 右侧堆栈页面 ──────────────────────────────
    // ElaCentralStackedWidget 默认按主窗口内容区绘制底板：圆角矩形向右、下各外扩 10px，
    // 在弹窗里右边框和下边框会被窗口边缘与底部按钮栏截掉，并与页面内卡片形成双层边框。
    // 页面内容已由各自的卡片承载，这里不绘制底板。
    _stackedWidget = new ElaCentralStackedWidget(this);
    _stackedWidget->setIsTransparent(true);
    mainLayout->addWidget(_stackedWidget, 1);

    // ── 按钮互斥组 ────────────────────────────────
    _buttonGroup = new QButtonGroup(this);
    _buttonGroup->setExclusive(true);
    connect(_buttonGroup, &QButtonGroup::idClicked,
            this, &VerticalTabWidget::setCurrentIndex);
}

int VerticalTabWidget::addTab(QWidget* page, const QString& label,
                              ElaIconType::IconName icon)
{
    const int id = _buttons.size();

    auto* button = new ElaToolButton(this);
    button->setText(label);
    button->setCheckable(true);
    button->setIsTransparent(true);
    button->setBorderRadius(6);
    button->setFixedHeight(40);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    button->setCursor(Qt::PointingHandCursor);
    QFont btnFont = button->font();
    btnFont.setPixelSize(13);
    button->setFont(btnFont);
    if (icon != ElaIconType::None) {
        button->setIconSize(QSize(18, 18));
        button->setElaIcon(icon);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    } else {
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    }

    _buttonGroup->addButton(button, id);
    // 插入到 stretch 之前（stretch 始终是最后一项）
    _buttonLayout->insertWidget(_buttonLayout->count() - 1, button);
    _stackedWidget->getContainerStackedWidget()->addWidget(page);

    _buttons.append(button);

    // 第一个标签页自动选中
    if (_buttons.size() == 1)
        setCurrentIndex(0);

    return id;
}

int VerticalTabWidget::count() const
{
    return _buttons.size();
}

int VerticalTabWidget::currentIndex() const
{
    return _currentIndex;
}

QWidget* VerticalTabWidget::widget(int index) const
{
    if (index < 0 || index >= _buttons.size())
        return nullptr;
    return _stackedWidget->getContainerStackedWidget()->widget(index);
}

QWidget* VerticalTabWidget::currentWidget() const
{
    return widget(_currentIndex);
}

QString VerticalTabWidget::tabText(int index) const
{
    if (index < 0 || index >= _buttons.size())
        return {};
    return _buttons.at(index)->text();
}

void VerticalTabWidget::setTabText(int index, const QString& text)
{
    if (index < 0 || index >= _buttons.size())
        return;
    _buttons.at(index)->setText(text);
    _buttons.at(index)->update();
}

void VerticalTabWidget::setCurrentIndex(int index)
{
    if (index < 0 || index >= _buttons.size() || index == _currentIndex)
        return;

    _currentIndex = index;
    _buttonGroup->button(index)->setChecked(true);
    _stackedWidget->getContainerStackedWidget()->setCurrentIndex(index);
    updateButtonSelection();
    emit currentChanged(index);
}

void VerticalTabWidget::removeTab(int index)
{
    if (index < 0 || index >= _buttons.size())
        return;

    // 移除按钮
    auto* button = _buttons.takeAt(index);
    _buttonGroup->removeButton(button);
    _buttonLayout->removeWidget(button);
    delete button;

    // 移除页面（不 delete，与 QTabWidget 行为一致：调用者拥有页面所有权）
    _stackedWidget->getContainerStackedWidget()->removeWidget(
        _stackedWidget->getContainerStackedWidget()->widget(index));

    // 重新映射 QButtonGroup ID
    for (int i = 0; i < _buttons.size(); ++i)
        _buttonGroup->setId(_buttons[i], i);

    // 调整当前索引
    if (_currentIndex == index) {
        _currentIndex = -1;
        if (!_buttons.isEmpty())
            setCurrentIndex(0);
        else
            emit currentChanged(-1);
    } else if (_currentIndex > index) {
        --_currentIndex;
        _stackedWidget->getContainerStackedWidget()->setCurrentIndex(_currentIndex);
        updateButtonSelection();
    }
}

void VerticalTabWidget::clear()
{
    while (count() > 0)
        removeTab(count() - 1);
}

void VerticalTabWidget::updateButtonSelection()
{
    for (int i = 0; i < _buttons.size(); ++i) {
        const bool selected = (i == _currentIndex);
        _buttons[i]->setProperty("active", selected);
        _buttons[i]->setIsSelected(selected);
        QFont btnFont = _buttons[i]->font();
        btnFont.setWeight(selected ? QFont::DemiBold : QFont::Normal);
        _buttons[i]->setFont(btnFont);
        _buttons[i]->update();
    }
}
