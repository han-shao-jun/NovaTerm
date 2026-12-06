/**
 * @file   VerticalTabWidget.h
 * @brief  垂直选项卡复合控件（纯 ElaWidgetTools：ElaScrollPageArea + ElaToolButton + ElaCentralStackedWidget）。
 *
 * 左侧垂直导航栏 + 右侧堆栈页面。API 对齐 QTabWidget，但选项卡栏固定于左侧。
 */
#pragma once

#include "ElaDef.h"
#include <QWidget>

class QButtonGroup;
class QVBoxLayout;
class ElaCentralStackedWidget;
class ElaToolButton;

/// 左侧垂直选项卡 + 右侧堆栈页面的复合控件。
/// API 对齐 QTabWidget，但选项卡栏固定于左侧。
class VerticalTabWidget : public QWidget
{
    Q_OBJECT

public:
    explicit VerticalTabWidget(QWidget* parent = nullptr);

    /// 添加一个选项卡（可选 Ela 图标），返回索引。
    int addTab(QWidget* page, const QString& label,
               ElaIconType::IconName icon = ElaIconType::None);

    int count() const;
    int currentIndex() const;
    QWidget* widget(int index) const;
    QWidget* currentWidget() const;

    QString tabText(int index) const;
    void setTabText(int index, const QString& text);

    void removeTab(int index);
    void clear();

public slots:
    void setCurrentIndex(int index);

signals:
    void currentChanged(int index);

private:
    void updateButtonSelection();

    QButtonGroup*            _buttonGroup   = nullptr;
    ElaCentralStackedWidget* _stackedWidget = nullptr;
    QVBoxLayout*             _buttonLayout  = nullptr;
    QList<ElaToolButton*>    _buttons;
    int                      _currentIndex  = -1;
};
